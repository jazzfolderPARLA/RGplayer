#include <SDL.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "ble_midi.hpp"
#include "config.hpp"
#include "font8x8.hpp"
#include "midi.hpp"
#include "synth.hpp"

namespace fs = std::filesystem;

static void audio_callback(void* userdata, Uint8* stream, int len) {
    auto* synth = static_cast<SynthEngine*>(userdata);
    int frames = len / (2 * static_cast<int>(sizeof(float)));
    synth->render(reinterpret_cast<float*>(stream), frames);
}

static SDL_AudioDeviceID open_audio(SynthEngine& synth, int samples) {
    SDL_AudioSpec want{}, have{};
    want.freq = 48000;
    want.format = AUDIO_F32SYS;
    want.channels = 2;
    want.samples = static_cast<Uint16>(samples);
    want.callback = audio_callback;
    want.userdata = &synth;
    SDL_AudioDeviceID dev = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
    if (dev != 0) SDL_PauseAudioDevice(dev, 0);
    return dev;
}

static std::vector<std::string> scan_soundfonts() {
    std::vector<std::string> dirs = {
        "/mnt/mmc/MUOS/soundfont",
        "/mnt/sdcard/MUOS/soundfont",
        "./sf2"
    };
    std::vector<std::string> files;
    for (const auto& d : dirs) {
        std::error_code ec;
        if (!fs::exists(d, ec)) continue;
        for (const auto& entry : fs::recursive_directory_iterator(d, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            std::string ext = entry.path().extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
            if (ext == ".sf2" || ext == ".sf3") {
                files.push_back(entry.path().string());
            }
        }
    }
    std::sort(files.begin(), files.end());
    return files;
}

static int read_cpu_percent(uint64_t& prev_total, uint64_t& prev_busy) {
    std::ifstream f("/proc/stat");
    std::string line;
    if (!std::getline(f, line)) return 0;
    std::istringstream ss(line);
    std::string cpu;
    uint64_t user = 0, nice = 0, sys = 0, idle = 0, iowait = 0, irq = 0, sirq = 0, steal = 0;
    ss >> cpu >> user >> nice >> sys >> idle >> iowait >> irq >> sirq >> steal;
    uint64_t total = user + nice + sys + idle + iowait + irq + sirq + steal;
    uint64_t busy = total - idle - iowait;
    int pct = 0;
    if (prev_total > 0 && total > prev_total) {
        pct = static_cast<int>(((busy - prev_busy) * 100ULL) / (total - prev_total));
    }
    prev_total = total;
    prev_busy = busy;
    return std::clamp(pct, 0, 100);
}

static std::string basename_of(const std::string& p) {
    if (p.empty()) return "(ninguno)";
    return fs::path(p).filename().string();
}

static std::string fit_str(const std::string& s, size_t max_len) {
    if (s.size() <= max_len) return s;
    return s.substr(0, max_len - 2) + "..";
}

int main(int, char**) {
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER | SDL_INIT_JOYSTICK) != 0) {
        std::fprintf(stderr, "SDL_Init error: %s\n", SDL_GetError());
        return 1;
    }
    SDL_DisableScreenSaver();

    SDL_Window* win = SDL_CreateWindow("ROBCO RGplayer",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 640, 480, SDL_WINDOW_SHOWN);
    SDL_Renderer* ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!ren) ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);

    SDL_GameController* pad = nullptr;
    for (int i = 0; i < SDL_NumJoysticks(); ++i) {
        if (SDL_IsGameController(i)) {
            pad = SDL_GameControllerOpen(i);
            if (pad) break;
        }
    }

    const std::string cfg_path = "./config.ini";
    AppConfig cfg = load_config(cfg_path);

    const int buf_options[4] = {128, 256, 512, 1024};
    int buf_idx = 1;
    for (int i = 0; i < 4; ++i) {
        if (buf_options[i] == cfg.buffer_samples) buf_idx = i;
    }

    SynthEngine synth;
    synth.init(48000.0);
    SDL_AudioDeviceID adev = open_audio(synth, buf_options[buf_idx]);

    MidiInput midi(synth);
    midi.start();

    BleMidi ble(synth);
    ble.start();

    std::vector<std::string> sf_files = scan_soundfonts();

    synth.set_volume(cfg.volume);
    synth.set_reverb(cfg.reverb);
    synth.set_vel_gamma(cfg.vel_gamma);
    synth.set_vel_mode(static_cast<VelCurveMode>(cfg.vel_mode));
    synth.set_vel_min(cfg.vel_min);
    synth.set_vel_max(cfg.vel_max);
    synth.set_transpose(cfg.transpose);
    synth.set_sustain_invert(cfg.sustain_invert);

    if (!cfg.sf2_path.empty() && fs::exists(cfg.sf2_path)) {
        if (synth.load_soundfont(cfg.sf2_path)) {
            synth.select_preset(cfg.preset_idx);
        }
    } else if (!sf_files.empty()) {
        synth.load_soundfont(sf_files[0]);
    }

    enum MenuRow {
        ROW_SF2 = 0, ROW_PRESET, ROW_BT, ROW_VOLUME, ROW_REVERB,
        ROW_VELCURVE, ROW_VELMIN, ROW_VELMAX, ROW_TRANSPOSE, ROW_SUSTAIN, ROW_BUFFER, ROW_COUNT
    };
    int selected = ROW_SF2;
    bool sf_browser = false;
    bool bt_browser = false;
    int sf_cursor = 0;
    int bt_cursor = 0;
    bool l2_held = false, r2_held = false;
    bool start_held = false, select_held = false;
    std::string toast_msg;
    Uint32 toast_until = 0;

    uint64_t prev_cpu_total = 0, prev_cpu_busy = 0;
    int cpu_pct = 0;
    Uint32 next_cpu_ms = 0;

    int hold_dx = 0, hold_dy = 0;
    Uint32 next_rep_ms = 0;

    auto show_toast = [&](const std::string& m) {
        toast_msg = m;
        toast_until = SDL_GetTicks() + 2000;
    };

    bool running = true;
    while (running) {
        Uint32 now_ms = SDL_GetTicks();
        if (now_ms >= next_cpu_ms) {
            cpu_pct = read_cpu_percent(prev_cpu_total, prev_cpu_busy);
            next_cpu_ms = now_ms + 500;
        }

        std::vector<BleDevice> bt_devs = bt_browser ? ble.devices() : std::vector<BleDevice>{};
        if (bt_browser && !bt_devs.empty() && bt_cursor >= static_cast<int>(bt_devs.size())) {
            bt_cursor = static_cast<int>(bt_devs.size()) - 1;
        }

        auto handle_action = [&](int dx, int dy, bool confirm, bool back, bool panic_btn, bool scan_btn) {
            if (panic_btn) {
                synth.panic();
                synth.reset_xruns();
                show_toast("> PANIC: NOTAS OFF / XRUN RESET");
            }
            if (scan_btn) {
                if (bt_browser) {
                    ble.start_scan();
                    show_toast("> ESCANEANDO BLE-MIDI...");
                    return;
                }
                sf_files = scan_soundfonts();
                sf_browser = !sf_browser;
                sf_cursor = 0;
                return;
            }
            if (bt_browser) {
                if (dy != 0 && !bt_devs.empty()) {
                    bt_cursor = (bt_cursor + dy + static_cast<int>(bt_devs.size())) % static_cast<int>(bt_devs.size());
                }
                if (confirm && !bt_devs.empty()) {
                    const auto& d = bt_devs[bt_cursor];
                    if (d.connected && ble.is_connected()) {
                        ble.disconnect_device();
                        show_toast("> BT DESCONECTADO");
                    } else {
                        ble.connect_device(d.path);
                        show_toast("> CONECTANDO " + (d.name.empty() ? d.address : d.name));
                    }
                    bt_browser = false;
                }
                if (back) {
                    ble.stop_scan();
                    bt_browser = false;
                }
                return;
            }
            if (sf_browser) {
                if (dy != 0 && !sf_files.empty()) {
                    sf_cursor = (sf_cursor + dy + static_cast<int>(sf_files.size())) % static_cast<int>(sf_files.size());
                }
                if (confirm && !sf_files.empty()) {
                    if (synth.load_soundfont(sf_files[sf_cursor])) {
                        show_toast("> LOADED: " + basename_of(sf_files[sf_cursor]));
                    } else {
                        show_toast("> ERROR CARGANDO SF2");
                    }
                    sf_browser = false;
                }
                if (back) sf_browser = false;
                return;
            }

            if (dy != 0) selected = (selected + dy + ROW_COUNT) % ROW_COUNT;

            if (selected == ROW_SF2 && (confirm || dx != 0)) {
                sf_files = scan_soundfonts();
                sf_browser = true;
                sf_cursor = 0;
            } else if (selected == ROW_BT && (confirm || dx != 0)) {
                bt_browser = true;
                bt_cursor = 0;
                ble.start_scan();
            } else if (selected == ROW_PRESET && dx != 0) {
                synth.select_preset(synth.current_preset_idx() + dx);
            } else if (selected == ROW_VOLUME && dx != 0) {
                synth.set_volume(synth.volume() + dx * 0.05f);
            } else if (selected == ROW_REVERB && dx != 0) {
                synth.set_reverb(synth.reverb() + dx * 0.05f);
            } else if (selected == ROW_VELCURVE && dx != 0) {
                if (synth.vel_mode() == VelCurveMode::Gamma) {
                    float ng = synth.vel_gamma() + dx * 0.10f;
                    if (ng > 2.45f) {
                        synth.set_vel_mode(VelCurveMode::Fixed100);
                    } else if (ng < 0.35f) {
                        synth.set_vel_mode(VelCurveMode::Fixed127);
                    } else {
                        synth.set_vel_gamma(ng);
                    }
                } else if (synth.vel_mode() == VelCurveMode::Fixed100) {
                    if (dx > 0) synth.set_vel_mode(VelCurveMode::Fixed127);
                    else { synth.set_vel_mode(VelCurveMode::Gamma); synth.set_vel_gamma(2.4f); }
                } else {
                    if (dx > 0) { synth.set_vel_mode(VelCurveMode::Gamma); synth.set_vel_gamma(0.4f); }
                    else synth.set_vel_mode(VelCurveMode::Fixed100);
                }
            } else if (selected == ROW_VELMIN && dx != 0) {
                synth.set_vel_min(synth.vel_min() + dx);
            } else if (selected == ROW_VELMAX && dx != 0) {
                synth.set_vel_max(synth.vel_max() + dx);
            } else if (selected == ROW_TRANSPOSE && dx != 0) {
                synth.set_transpose(synth.transpose() + dx);
            } else if (selected == ROW_SUSTAIN && (dx != 0 || confirm)) {
                synth.set_sustain_invert(!synth.sustain_invert());
            } else if (selected == ROW_BUFFER && dx != 0) {
                buf_idx = std::clamp(buf_idx + dx, 0, 3);
                if (adev != 0) SDL_CloseAudioDevice(adev);
                synth.reset_xruns();
                adev = open_audio(synth, buf_options[buf_idx]);
                show_toast("> BUFFER: " + std::to_string(buf_options[buf_idx]) + " SMP");
            }
        };

        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) running = false;
            else if (ev.type == SDL_CONTROLLERDEVICEADDED && !pad) {
                pad = SDL_GameControllerOpen(ev.cdevice.which);
            } else if (ev.type == SDL_CONTROLLERBUTTONDOWN) {
                switch (ev.cbutton.button) {
                    case SDL_CONTROLLER_BUTTON_DPAD_UP:    handle_action(0, -1, false, false, false, false); next_rep_ms = now_ms + 300; break;
                    case SDL_CONTROLLER_BUTTON_DPAD_DOWN:  handle_action(0,  1, false, false, false, false); next_rep_ms = now_ms + 300; break;
                    case SDL_CONTROLLER_BUTTON_DPAD_LEFT:  handle_action(-1, 0, false, false, false, false); next_rep_ms = now_ms + 300; break;
                    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: handle_action( 1, 0, false, false, false, false); next_rep_ms = now_ms + 300; break;
                    case SDL_CONTROLLER_BUTTON_A:          handle_action(0, 0, true, false, false, false); break;
                    case SDL_CONTROLLER_BUTTON_B:          handle_action(0, 0, false, true, false, false); break;
                    case SDL_CONTROLLER_BUTTON_X:          handle_action(0, 0, false, false, true, false); break;
                    case SDL_CONTROLLER_BUTTON_Y:          handle_action(0, 0, false, false, false, true); break;
                    case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:  synth.select_preset(synth.current_preset_idx() - 1); break;
                    case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: synth.select_preset(synth.current_preset_idx() + 1); break;
                    case SDL_CONTROLLER_BUTTON_START:  start_held = true; break;
                    case SDL_CONTROLLER_BUTTON_BACK:   select_held = true; break;
                    case SDL_CONTROLLER_BUTTON_GUIDE:  running = false; break;
                    default: break;
                }
                if (start_held && select_held) running = false;
            } else if (ev.type == SDL_CONTROLLERBUTTONUP) {
                if (ev.cbutton.button == SDL_CONTROLLER_BUTTON_START) start_held = false;
                if (ev.cbutton.button == SDL_CONTROLLER_BUTTON_BACK) select_held = false;
            } else if (ev.type == SDL_CONTROLLERAXISMOTION) {
                if (ev.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT) {
                    bool now = ev.caxis.value > 16000;
                    if (now && !l2_held) synth.set_transpose(synth.transpose() - 1);
                    l2_held = now;
                } else if (ev.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT) {
                    bool now = ev.caxis.value > 16000;
                    if (now && !r2_held) synth.set_transpose(synth.transpose() + 1);
                    r2_held = now;
                }
            } else if (ev.type == SDL_KEYDOWN && !ev.key.repeat) {
                switch (ev.key.keysym.sym) {
                    case SDLK_UP:     handle_action(0, -1, false, false, false, false); next_rep_ms = now_ms + 300; break;
                    case SDLK_DOWN:   handle_action(0,  1, false, false, false, false); next_rep_ms = now_ms + 300; break;
                    case SDLK_LEFT:   handle_action(-1, 0, false, false, false, false); next_rep_ms = now_ms + 300; break;
                    case SDLK_RIGHT:  handle_action( 1, 0, false, false, false, false); next_rep_ms = now_ms + 300; break;
                    case SDLK_RETURN: handle_action(0, 0, true, false, false, false); break;
                    case SDLK_ESCAPE: running = false; break;
                    default: break;
                }
            }
        }

        // Auto-repeticion suave al mantener cruceta pulsada
        hold_dx = 0; hold_dy = 0;
        if (pad) {
            if (SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_DPAD_LEFT))  hold_dx = -1;
            if (SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_DPAD_RIGHT)) hold_dx =  1;
            if (SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_DPAD_UP))    hold_dy = -1;
            if (SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_DPAD_DOWN))  hold_dy =  1;
        }
        const Uint8* ks = SDL_GetKeyboardState(nullptr);
        if (ks[SDL_SCANCODE_LEFT])  hold_dx = -1;
        if (ks[SDL_SCANCODE_RIGHT]) hold_dx =  1;
        if (ks[SDL_SCANCODE_UP])    hold_dy = -1;
        if (ks[SDL_SCANCODE_DOWN])  hold_dy =  1;

        if ((hold_dx != 0 || hold_dy != 0) && now_ms >= next_rep_ms) {
            int step = (selected == ROW_VELMIN || selected == ROW_VELMAX) ? 2 : 1;
            handle_action(hold_dx * step, hold_dy, false, false, false, false);
            next_rep_ms = now_ms + 55;
        }

        // ============================================================
        // PALETA MONOCROMA FALLOUT / ROBCO TERMINAL (FOSFORO VERDE)
        // ============================================================
        SDL_Color bg_crt    {  3,  12,   6, 255};
        SDL_Color bg_panel  {  7,  24,  12, 255};
        SDL_Color ph_bright { 52, 255, 118, 255};
        SDL_Color ph_mid    { 26, 165,  72, 255};
        SDL_Color ph_dim    { 12,  76,  36, 255};
        SDL_Color ph_dark   {  2,   8,   4, 255};

        SDL_SetRenderDrawColor(ren, bg_crt.r, bg_crt.g, bg_crt.b, 255);
        SDL_RenderClear(ren);

        // Marco exterior doble CRT
        SDL_SetRenderDrawColor(ren, ph_mid.r, ph_mid.g, ph_mid.b, 255);
        SDL_Rect outer1{4, 4, 632, 472};
        SDL_RenderDrawRect(ren, &outer1);
        SDL_SetRenderDrawColor(ren, ph_dim.r, ph_dim.g, ph_dim.b, 255);
        SDL_Rect outer2{7, 7, 626, 466};
        SDL_RenderDrawRect(ren, &outer2);

        // Cabecera ROBCO
        SDL_Rect topbar{8, 8, 624, 30};
        SDL_SetRenderDrawColor(ren, bg_panel.r, bg_panel.g, bg_panel.b, 255);
        SDL_RenderFillRect(ren, &topbar);
        SDL_SetRenderDrawColor(ren, ph_mid.r, ph_mid.g, ph_mid.b, 255);
        SDL_RenderDrawLine(ren, 8, 38, 631, 38);

        draw_text(ren, 16, 15, "ROBCO v0.4", ph_bright, 2);
        std::string top_midi = midi.has_device() ? midi.status_text()
                             : (ble.is_connected() ? ble.status_text() : "NO MIDI DEV");
        bool any_midi = midi.has_device() || ble.is_connected();
        draw_text(ren, 200, 15, fit_str(top_midi, 20), any_midi ? ph_bright : ph_mid, 2);

        char vbuf[32];
        std::snprintf(vbuf, sizeof(vbuf), "V:%2d", synth.active_voices());
        draw_text(ren, 558, 15, vbuf, ph_bright, 2);

        if (bt_browser) {
            draw_text(ren, 20, 52, "> ROBCO BLE-MIDI SCAN  [A:LINK  Y:RESCAN  B:EXIT]", ph_bright, 1);
            SDL_SetRenderDrawColor(ren, ph_dim.r, ph_dim.g, ph_dim.b, 255);
            SDL_RenderDrawLine(ren, 18, 66, 622, 66);
            if (bt_devs.empty()) {
                draw_text(ren, 20, 96, "> BUSCANDO ADAPTADORES BLE-MIDI...", ph_bright, 2);
                draw_text(ren, 20, 128, "  ENCIENDE EL ADAPTADOR MIDI BT", ph_mid, 2);
            } else {
                int start_i = std::max(0, bt_cursor - 4);
                int end_i = std::min(static_cast<int>(bt_devs.size()), start_i + 9);
                for (int i = start_i; i < end_i; ++i) {
                    int y = 78 + (i - start_i) * 28;
                    bool sel = (i == bt_cursor);
                    if (sel) {
                        SDL_Rect r{16, y - 3, 608, 22};
                        SDL_SetRenderDrawColor(ren, ph_bright.r, ph_bright.g, ph_bright.b, 255);
                        SDL_RenderFillRect(ren, &r);
                    }
                    const auto& d = bt_devs[i];
                    std::string tag = d.connected ? "[OK] " : (d.has_midi_uuid ? "[MIDI] " : "[BT] ");
                    std::string nm = (sel ? "> " : "  ") + tag + (d.name.empty() ? d.address : d.name);
                    SDL_Color col = sel ? bg_crt : (d.connected || d.has_midi_uuid ? ph_bright : ph_mid);
                    draw_text(ren, 20, y, fit_str(nm, 36), col, 2);
                }
            }
        } else if (sf_browser) {
            draw_text(ren, 20, 52, "> SOUNDFONT DIRECTORY (.SF2/.SF3)  [A:LOAD  B:EXIT]", ph_bright, 1);
            SDL_SetRenderDrawColor(ren, ph_dim.r, ph_dim.g, ph_dim.b, 255);
            SDL_RenderDrawLine(ren, 18, 66, 622, 66);
            if (sf_files.empty()) {
                draw_text(ren, 20, 96, "> NO SE ENCONTRARON ARCHIVOS .SF2", ph_bright, 2);
                draw_text(ren, 20, 128, "  COPIALOS EN: MUOS/soundfont/", ph_mid, 2);
            } else {
                int start_i = std::max(0, sf_cursor - 4);
                int end_i = std::min(static_cast<int>(sf_files.size()), start_i + 9);
                for (int i = start_i; i < end_i; ++i) {
                    int y = 78 + (i - start_i) * 28;
                    bool sel = (i == sf_cursor);
                    if (sel) {
                        SDL_Rect r{16, y - 3, 608, 22};
                        SDL_SetRenderDrawColor(ren, ph_bright.r, ph_bright.g, ph_bright.b, 255);
                        SDL_RenderFillRect(ren, &r);
                    }
                    std::string nm = (sel ? "> " : "  ") + basename_of(sf_files[i]);
                    draw_text(ren, 20, y, fit_str(nm, 36), sel ? bg_crt : ph_bright, 2);
                }
            }
        } else {
            auto draw_row = [&](int idx, const std::string& label, const std::string& val) {
                int y = 48 + idx * 28;
                bool sel = (selected == idx);
                if (sel) {
                    SDL_Rect r{14, y - 3, 438, 22};
                    SDL_SetRenderDrawColor(ren, ph_bright.r, ph_bright.g, ph_bright.b, 255);
                    SDL_RenderFillRect(ren, &r);
                    draw_text(ren, 18, y, ">" + label, bg_crt, 2);
                    draw_text(ren, 186, y, val, bg_crt, 2);
                } else {
                    draw_text(ren, 18, y, " " + label, ph_mid, 2);
                    draw_text(ren, 186, y, val, ph_bright, 2);
                }
            };

            draw_row(ROW_SF2, "SF2:", fit_str(basename_of(synth.current_sf2_path()), 16));

            std::string p_str = "(SIN PRESETS)";
            if (!synth.presets().empty() && synth.current_preset_idx() >= 0) {
                const auto& pr = synth.presets()[synth.current_preset_idx()];
                char pbuf[64];
                std::snprintf(pbuf, sizeof(pbuf), "%03d:%03d %s", pr.bank, pr.program, pr.name.c_str());
                p_str = fit_str(pbuf, 16);
            }
            draw_row(ROW_PRESET, "PRESET:", p_str);

            std::string bt_raw = ble.status_text();
            std::string bt_val = ble.is_connected()
                ? fit_str(bt_raw.size() > 4 ? bt_raw.substr(4) : bt_raw, 16)
                : "[LINK BLE]";
            draw_row(ROW_BT, "BT MIDI:", bt_val);

            char buf[48];
            std::snprintf(buf, sizeof(buf), "%3d%%", static_cast<int>(std::lround(synth.volume() * 100.0f)));
            draw_row(ROW_VOLUME, "VOLUMEN:", buf);

            std::snprintf(buf, sizeof(buf), "%3d%%", static_cast<int>(std::lround(synth.reverb() * 100.0f)));
            draw_row(ROW_REVERB, "REVERB:", buf);

            if (synth.vel_mode() == VelCurveMode::Fixed100) {
                draw_row(ROW_VELCURVE, "VEL CRV:", "FIJA 100");
            } else if (synth.vel_mode() == VelCurveMode::Fixed127) {
                draw_row(ROW_VELCURVE, "VEL CRV:", "FIJA 127");
            } else {
                const char* tag = synth.vel_gamma() < 0.85f ? "SUAVE"
                                : (synth.vel_gamma() > 1.15f ? "DURA" : "LINEAL");
                std::snprintf(buf, sizeof(buf), "%s %.1f", tag, synth.vel_gamma());
                draw_row(ROW_VELCURVE, "VEL CRV:", buf);
            }

            std::snprintf(buf, sizeof(buf), "%3d", synth.vel_min());
            draw_row(ROW_VELMIN, "VEL MIN:", buf);

            std::snprintf(buf, sizeof(buf), "%3d", synth.vel_max());
            draw_row(ROW_VELMAX, "VEL MAX:", buf);

            std::snprintf(buf, sizeof(buf), "%+d ST", synth.transpose());
            draw_row(ROW_TRANSPOSE, "TRANSP:", buf);

            draw_row(ROW_SUSTAIN, "SUSTAIN:", synth.sustain_invert() ? "INVERT" : "NORMAL");

            float ms = (buf_options[buf_idx] / 48.0f);
            std::snprintf(buf, sizeof(buf), "%d (%.1fms)", buf_options[buf_idx], ms);
            draw_row(ROW_BUFFER, "BUFFER:", buf);

            // Panel derecho osciloscopio / telemetria RobCo
            SDL_Rect gbox{464, 46, 160, 156};
            SDL_SetRenderDrawColor(ren, bg_panel.r, bg_panel.g, bg_panel.b, 255);
            SDL_RenderFillRect(ren, &gbox);
            SDL_SetRenderDrawColor(ren, ph_mid.r, ph_mid.g, ph_mid.b, 255);
            SDL_RenderDrawRect(ren, &gbox);
            draw_text(ren, 472, 53, "VEL RESPONSE", ph_mid, 1);

            // Rejilla interna 4x4
            SDL_SetRenderDrawColor(ren, ph_dim.r, ph_dim.g, ph_dim.b, 255);
            for (int g = 1; g < 4; ++g) {
                SDL_RenderDrawLine(ren, 474 + (g * 140) / 4, 68, 474 + (g * 140) / 4, 192);
                SDL_RenderDrawLine(ren, 474, 68 + (g * 124) / 4, 614, 68 + (g * 124) / 4);
            }
            SDL_Rect plot_frame{474, 68, 140, 124};
            SDL_RenderDrawRect(ren, &plot_frame);

            int prev_gx = 474, prev_gy = 192;
            SDL_SetRenderDrawColor(ren, ph_bright.r, ph_bright.g, ph_bright.b, 255);
            for (int v = 1; v <= 127; v += 2) {
                int mv = synth.map_velocity(v);
                int gx = 474 + (v * 140) / 127;
                int gy = 192 - (mv * 124) / 127;
                if (v > 1) {
                    SDL_RenderDrawLine(ren, prev_gx, prev_gy, gx, gy);
                    SDL_RenderDrawLine(ren, prev_gx, prev_gy + 1, gx, gy + 1);
                }
                prev_gx = gx;
                prev_gy = gy;
            }

            // Sustain + VU monocromo
            if (synth.sustain_on()) {
                SDL_Rect sb{464, 210, 160, 14};
                SDL_SetRenderDrawColor(ren, ph_bright.r, ph_bright.g, ph_bright.b, 255);
                SDL_RenderFillRect(ren, &sb);
                draw_text(ren, 472, 213, "SUSTAIN: ACTIVE", bg_crt, 1);
            } else {
                draw_text(ren, 464, 213, "SUSTAIN: OFF", ph_mid, 1);
            }

            SDL_Rect vu_bg{464, 230, 160, 14};
            SDL_SetRenderDrawColor(ren, bg_panel.r, bg_panel.g, bg_panel.b, 255);
            SDL_RenderFillRect(ren, &vu_bg);
            SDL_SetRenderDrawColor(ren, ph_dim.r, ph_dim.g, ph_dim.b, 255);
            SDL_RenderDrawRect(ren, &vu_bg);
            int vu_w = static_cast<int>(std::clamp(synth.peak_level(), 0.0f, 1.0f) * 156.0f);
            SDL_Rect vu_fg{466, 232, vu_w, 10};
            SDL_SetRenderDrawColor(ren, ph_bright.r, ph_bright.g, ph_bright.b, 255);
            SDL_RenderFillRect(ren, &vu_fg);

            int dsp = synth.dsp_load_pct();
            int xr = synth.xruns();
            std::snprintf(buf, sizeof(buf), "CPU:%3d%%", cpu_pct);
            draw_text(ren, 464, 256, buf, ph_bright, 2);

            std::snprintf(buf, sizeof(buf), "DSP:%3d%%", dsp);
            draw_text(ren, 464, 282, buf, ph_bright, 2);

            if (xr > 0) {
                SDL_Rect xb{464, 306, 160, 22};
                SDL_SetRenderDrawColor(ren, ph_bright.r, ph_bright.g, ph_bright.b, 255);
                SDL_RenderFillRect(ren, &xb);
                std::snprintf(buf, sizeof(buf), "XRUN:%d", xr);
                draw_text(ren, 468, 309, buf, bg_crt, 2);
            } else {
                draw_text(ren, 464, 309, "XRUN:0", ph_mid, 2);
            }
        }

        // Teclado visual monocromo terminal (A0 = 21 .. C8 = 108)
        const int kb_y = 368;
        int wx = 20;
        for (int k = 21; k <= 108; ++k) {
            int n = k % 12;
            bool is_black = (n == 1 || n == 3 || n == 6 || n == 8 || n == 10);
            if (!is_black) {
                SDL_Rect wk{wx, kb_y, 10, 56};
                if (synth.key_active(k)) {
                    SDL_SetRenderDrawColor(ren, ph_bright.r, ph_bright.g, ph_bright.b, 255);
                } else {
                    SDL_SetRenderDrawColor(ren, bg_panel.r, bg_panel.g, bg_panel.b, 255);
                }
                SDL_RenderFillRect(ren, &wk);
                SDL_SetRenderDrawColor(ren, ph_mid.r, ph_mid.g, ph_mid.b, 255);
                SDL_RenderDrawRect(ren, &wk);
                wx += 11;
            }
        }
        wx = 20;
        for (int k = 21; k <= 108; ++k) {
            int n = k % 12;
            bool is_black = (n == 1 || n == 3 || n == 6 || n == 8 || n == 10);
            if (is_black) {
                SDL_Rect bk{wx - 4, kb_y, 7, 34};
                if (synth.key_active(k)) {
                    SDL_SetRenderDrawColor(ren, ph_bright.r, ph_bright.g, ph_bright.b, 255);
                } else {
                    SDL_SetRenderDrawColor(ren, ph_dark.r, ph_dark.g, ph_dark.b, 255);
                }
                SDL_RenderFillRect(ren, &bk);
                SDL_SetRenderDrawColor(ren, ph_dim.r, ph_dim.g, ph_dim.b, 255);
                SDL_RenderDrawRect(ren, &bk);
            } else {
                wx += 11;
            }
        }

        // Pie de terminal / avisos
        if (SDL_GetTicks() < toast_until && !toast_msg.empty()) {
            SDL_Rect tb{14, 434, 612, 26};
            SDL_SetRenderDrawColor(ren, ph_bright.r, ph_bright.g, ph_bright.b, 255);
            SDL_RenderFillRect(ren, &tb);
            draw_text(ren, 20, 439, fit_str(toast_msg, 37), bg_crt, 2);
        } else {
            draw_text(ren, 16, 434, "D-PAD:AJUSTAR  L1/R1:PRESET  L2/R2:TRANSP", ph_mid, 1);
            draw_text(ren, 16, 450, "Y:SF2  X:PANIC/RST  START+SELECT:SALIR", ph_mid, 1);
        }

        // Efecto CRT Scanlines sutiles
        SDL_SetRenderDrawColor(ren, 0, 0, 0, 52);
        for (int sy = 0; sy < 480; sy += 2) {
            SDL_RenderDrawLine(ren, 0, sy, 639, sy);
        }

        SDL_RenderPresent(ren);
    }

    cfg.sf2_path = synth.current_sf2_path();
    cfg.preset_idx = synth.current_preset_idx();
    cfg.volume = synth.volume();
    cfg.reverb = synth.reverb();
    cfg.vel_gamma = synth.vel_gamma();
    cfg.vel_mode = static_cast<int>(synth.vel_mode());
    cfg.vel_min = synth.vel_min();
    cfg.vel_max = synth.vel_max();
    cfg.transpose = synth.transpose();
    cfg.buffer_samples = buf_options[buf_idx];
    cfg.sustain_invert = synth.sustain_invert();
    save_config(cfg_path, cfg);

    ble.stop();
    midi.stop();
    if (adev != 0) SDL_CloseAudioDevice(adev);
    if (pad) SDL_GameControllerClose(pad);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
