#include <SDL.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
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

    SDL_Window* win = SDL_CreateWindow("RGplayer",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 640, 480, SDL_WINDOW_SHOWN);
    SDL_Renderer* ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!ren) ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);

    SDL_GameController* pad = nullptr;
    for (int i = 0; i < SDL_NumJoysticks(); ++i) {
        if (SDL_IsGameController(i)) {
            pad = SDL_GameControllerOpen(i);
            if (pad) break;
        }
    }

    SynthEngine synth;
    synth.init(48000.0);

    SDL_AudioSpec want{}, have{};
    want.freq = 48000;
    want.format = AUDIO_F32SYS;
    want.channels = 2;
    want.samples = 256;
    want.callback = audio_callback;
    want.userdata = &synth;

    SDL_AudioDeviceID adev = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
    if (adev != 0) SDL_PauseAudioDevice(adev, 0);

    MidiInput midi(synth);
    midi.start();

    BleMidi ble(synth);
    ble.start();

    const std::string cfg_path = "./config.ini";
    AppConfig cfg = load_config(cfg_path);
    std::vector<std::string> sf_files = scan_soundfonts();

    synth.set_volume(cfg.volume);
    synth.set_reverb(cfg.reverb);
    synth.set_vel_gamma(cfg.vel_gamma);
    synth.set_vel_mode(static_cast<VelCurveMode>(cfg.vel_mode));
    synth.set_transpose(cfg.transpose);

    if (!cfg.sf2_path.empty() && fs::exists(cfg.sf2_path)) {
        if (synth.load_soundfont(cfg.sf2_path)) {
            synth.select_preset(cfg.preset_idx);
        }
    } else if (!sf_files.empty()) {
        synth.load_soundfont(sf_files[0]);
    }

    enum MenuRow { ROW_SF2 = 0, ROW_PRESET, ROW_BT, ROW_VOLUME, ROW_REVERB, ROW_VELCURVE, ROW_TRANSPOSE, ROW_COUNT };
    int selected = ROW_SF2;
    bool sf_browser = false;
    bool bt_browser = false;
    int sf_cursor = 0;
    int bt_cursor = 0;
    bool l2_held = false, r2_held = false;
    bool start_held = false, select_held = false;
    std::string toast_msg;
    Uint32 toast_until = 0;

    auto show_toast = [&](const std::string& m) {
        toast_msg = m;
        toast_until = SDL_GetTicks() + 2000;
    };

    bool running = true;
    while (running) {
        std::vector<BleDevice> bt_devs = bt_browser ? ble.devices() : std::vector<BleDevice>{};
        if (bt_browser && !bt_devs.empty() && bt_cursor >= static_cast<int>(bt_devs.size())) {
            bt_cursor = static_cast<int>(bt_devs.size()) - 1;
        }

        auto handle_action = [&](int dx, int dy, bool confirm, bool back, bool panic_btn, bool scan_btn) {
            if (panic_btn) {
                synth.panic();
                show_toast("MIDI Panic! Todas las notas apagadas");
            }
            if (scan_btn) {
                if (bt_browser) {
                    ble.start_scan();
                    show_toast("Escaneando BLE-MIDI...");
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
                        show_toast("BT Desconectado");
                    } else {
                        ble.connect_device(d.path);
                        show_toast("Conectando " + (d.name.empty() ? d.address : d.name));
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
                        show_toast("Cargado: " + basename_of(sf_files[sf_cursor]));
                    } else {
                        show_toast("Error al cargar SF2");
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
            } else if (selected == ROW_TRANSPOSE && dx != 0) {
                synth.set_transpose(synth.transpose() + dx);
            }
        };

        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) running = false;
            else if (ev.type == SDL_CONTROLLERDEVICEADDED && !pad) {
                pad = SDL_GameControllerOpen(ev.cdevice.which);
            } else if (ev.type == SDL_CONTROLLERBUTTONDOWN) {
                switch (ev.cbutton.button) {
                    case SDL_CONTROLLER_BUTTON_DPAD_UP:    handle_action(0, -1, false, false, false, false); break;
                    case SDL_CONTROLLER_BUTTON_DPAD_DOWN:  handle_action(0,  1, false, false, false, false); break;
                    case SDL_CONTROLLER_BUTTON_DPAD_LEFT:  handle_action(-1, 0, false, false, false, false); break;
                    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: handle_action( 1, 0, false, false, false, false); break;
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
            } else if (ev.type == SDL_KEYDOWN) {
                switch (ev.key.keysym.sym) {
                    case SDLK_UP:     handle_action(0, -1, false, false, false, false); break;
                    case SDLK_DOWN:   handle_action(0,  1, false, false, false, false); break;
                    case SDLK_LEFT:   handle_action(-1, 0, false, false, false, false); break;
                    case SDLK_RIGHT:  handle_action( 1, 0, false, false, false, false); break;
                    case SDLK_RETURN: handle_action(0, 0, true, false, false, false); break;
                    case SDLK_ESCAPE: running = false; break;
                    default: break;
                }
            }
        }

        // Renderizado UI 640x480
        SDL_SetRenderDrawColor(ren, 18, 22, 30, 255);
        SDL_RenderClear(ren);

        SDL_Color white{240, 244, 248, 255};
        SDL_Color muted{140, 152, 170, 255};
        SDL_Color accent{80, 200, 255, 255};
        SDL_Color green{90, 225, 140, 255};
        SDL_Color warn{255, 190, 80, 255};

        // Barra superior
        SDL_Rect topbar{0, 0, 640, 44};
        SDL_SetRenderDrawColor(ren, 28, 34, 46, 255);
        SDL_RenderFillRect(ren, &topbar);

        draw_text(ren, 12, 14, "RGplayer", accent, 2);
        std::string top_midi = midi.has_device() ? midi.status_text()
                             : (ble.is_connected() ? ble.status_text() : "MIDI: USB/BT");
        bool any_midi = midi.has_device() || ble.is_connected();
        draw_text(ren, 160, 14, fit_str(top_midi, 22), any_midi ? green : warn, 2);

        char vbuf[32];
        std::snprintf(vbuf, sizeof(vbuf), "V:%2d", synth.active_voices());
        draw_text(ren, 556, 14, vbuf, white, 2);

        if (bt_browser) {
            draw_text(ren, 20, 58, "BLUETOOTH MIDI (BLE) - A: Conectar | Y: Buscar | B: Volver", accent, 1);
            if (bt_devs.empty()) {
                draw_text(ren, 20, 100, "Buscando adaptadores BLE-MIDI...", warn, 2);
                draw_text(ren, 20, 134, "Enciende el adaptador MIDI BT", muted, 2);
            } else {
                int start_i = std::max(0, bt_cursor - 4);
                int end_i = std::min(static_cast<int>(bt_devs.size()), start_i + 8);
                for (int i = start_i; i < end_i; ++i) {
                    int y = 86 + (i - start_i) * 30;
                    if (i == bt_cursor) {
                        SDL_Rect sel{16, y - 4, 608, 24};
                        SDL_SetRenderDrawColor(ren, 45, 70, 110, 255);
                        SDL_RenderFillRect(ren, &sel);
                    }
                    const auto& d = bt_devs[i];
                    std::string tag = d.connected ? "[OK] " : (d.has_midi_uuid ? "[MIDI] " : "[BT] ");
                    std::string nm = tag + (d.name.empty() ? d.address : d.name);
                    SDL_Color col = d.connected ? green : (d.has_midi_uuid ? accent : (i == bt_cursor ? white : muted));
                    draw_text(ren, 24, y, fit_str(nm, 36), col, 2);
                }
            }
        } else if (sf_browser) {
            draw_text(ren, 20, 60, "SELECCIONAR SOUNDFONT (.sf2 / .sf3)", accent, 2);
            if (sf_files.empty()) {
                draw_text(ren, 20, 110, "No se encontraron archivos .sf2", warn, 2);
                draw_text(ren, 20, 140, "Copialos en: MUOS/soundfont/", muted, 2);
            } else {
                int start_i = std::max(0, sf_cursor - 4);
                int end_i = std::min(static_cast<int>(sf_files.size()), start_i + 8);
                for (int i = start_i; i < end_i; ++i) {
                    int y = 96 + (i - start_i) * 30;
                    if (i == sf_cursor) {
                        SDL_Rect sel{16, y - 4, 608, 24};
                        SDL_SetRenderDrawColor(ren, 45, 70, 110, 255);
                        SDL_RenderFillRect(ren, &sel);
                    }
                    draw_text(ren, 24, y, fit_str(basename_of(sf_files[i]), 36),
                              i == sf_cursor ? white : muted, 2);
                }
            }
        } else {
            auto draw_row = [&](int idx, const std::string& label, const std::string& val, SDL_Color val_col) {
                int y = 58 + idx * 40;
                if (selected == idx) {
                    SDL_Rect sel{14, y - 5, 436, 28};
                    SDL_SetRenderDrawColor(ren, 38, 56, 86, 255);
                    SDL_RenderFillRect(ren, &sel);
                }
                draw_text(ren, 22, y + 1, label, selected == idx ? accent : muted, 2);
                draw_text(ren, 186, y + 1, val, val_col, 2);
            };

            draw_row(ROW_SF2, "SF2:", fit_str(basename_of(synth.current_sf2_path()), 16), white);

            std::string p_str = "(sin presets)";
            if (!synth.presets().empty() && synth.current_preset_idx() >= 0) {
                const auto& pr = synth.presets()[synth.current_preset_idx()];
                char pbuf[64];
                std::snprintf(pbuf, sizeof(pbuf), "%03d:%03d %s", pr.bank, pr.program, pr.name.c_str());
                p_str = fit_str(pbuf, 16);
            }
            draw_row(ROW_PRESET, "Preset:", p_str, white);

            std::string bt_val = ble.is_connected() ? fit_str(ble.status_text().substr(4), 16) : "Conectar [A]";
            draw_row(ROW_BT, "BT MIDI:", bt_val, ble.is_connected() ? green : accent);

            char buf[32];
            std::snprintf(buf, sizeof(buf), "%3d%%", static_cast<int>(std::lround(synth.volume() * 100.0f)));
            draw_row(ROW_VOLUME, "Volumen:", buf, white);

            std::snprintf(buf, sizeof(buf), "%3d%%", static_cast<int>(std::lround(synth.reverb() * 100.0f)));
            draw_row(ROW_REVERB, "Reverb:", buf, white);

            if (synth.vel_mode() == VelCurveMode::Fixed100) {
                draw_row(ROW_VELCURVE, "Vel Curv:", "Fija 100", white);
            } else if (synth.vel_mode() == VelCurveMode::Fixed127) {
                draw_row(ROW_VELCURVE, "Vel Curv:", "Fija 127", white);
            } else {
                const char* tag = synth.vel_gamma() < 0.85f ? "Suave"
                                : (synth.vel_gamma() > 1.15f ? "Dura" : "Lineal");
                std::snprintf(buf, sizeof(buf), "%s (%.1f)", tag, synth.vel_gamma());
                draw_row(ROW_VELCURVE, "Vel Curv:", buf, white);
            }

            std::snprintf(buf, sizeof(buf), "%+d st", synth.transpose());
            draw_row(ROW_TRANSPOSE, "Transpos:", buf, white);

            // Panel derecho: Grafica de curva de velocidad + Sustain + VU
            SDL_Rect gbox{464, 58, 160, 160};
            SDL_SetRenderDrawColor(ren, 26, 32, 44, 255);
            SDL_RenderFillRect(ren, &gbox);
            SDL_SetRenderDrawColor(ren, 65, 80, 105, 255);
            SDL_RenderDrawRect(ren, &gbox);
            draw_text(ren, 474, 66, "VEL CURVE", muted, 1);

            int prev_gx = 474, prev_gy = 208;
            SDL_SetRenderDrawColor(ren, 80, 200, 255, 255);
            for (int v = 1; v <= 127; v += 2) {
                int mv = synth.map_velocity(v);
                int gx = 474 + (v * 140) / 127;
                int gy = 208 - (mv * 124) / 127;
                if (v > 1) SDL_RenderDrawLine(ren, prev_gx, prev_gy, gx, gy);
                prev_gx = gx;
                prev_gy = gy;
            }

            draw_text(ren, 464, 232, synth.sustain_on() ? "SUSTAIN: ON" : "SUSTAIN: OFF",
                      synth.sustain_on() ? green : muted, 1);

            SDL_Rect vu_bg{464, 254, 160, 16};
            SDL_SetRenderDrawColor(ren, 26, 32, 44, 255);
            SDL_RenderFillRect(ren, &vu_bg);
            int vu_w = static_cast<int>(std::clamp(synth.peak_level(), 0.0f, 1.0f) * 160.0f);
            SDL_Rect vu_fg{464, 254, vu_w, 16};
            SDL_SetRenderDrawColor(ren, vu_w > 135 ? 255 : 90, vu_w > 135 ? 90 : 225, 110, 255);
            SDL_RenderFillRect(ren, &vu_fg);
        }

        // Teclado visual (A0 = 21 .. C8 = 108)
        const int kb_y = 352;
        int wx = 20;
        for (int k = 21; k <= 108; ++k) {
            int n = k % 12;
            bool is_black = (n == 1 || n == 3 || n == 6 || n == 8 || n == 10);
            if (!is_black) {
                SDL_Rect wk{wx, kb_y, 10, 62};
                if (synth.key_active(k)) SDL_SetRenderDrawColor(ren, 80, 200, 255, 255);
                else SDL_SetRenderDrawColor(ren, 225, 230, 238, 255);
                SDL_RenderFillRect(ren, &wk);
                SDL_SetRenderDrawColor(ren, 40, 45, 55, 255);
                SDL_RenderDrawRect(ren, &wk);
                wx += 11;
            }
        }
        wx = 20;
        for (int k = 21; k <= 108; ++k) {
            int n = k % 12;
            bool is_black = (n == 1 || n == 3 || n == 6 || n == 8 || n == 10);
            if (is_black) {
                SDL_Rect bk{wx - 4, kb_y, 7, 38};
                if (synth.key_active(k)) SDL_SetRenderDrawColor(ren, 255, 180, 60, 255);
                else SDL_SetRenderDrawColor(ren, 25, 28, 36, 255);
                SDL_RenderFillRect(ren, &bk);
            } else {
                wx += 11;
            }
        }

        if (SDL_GetTicks() < toast_until && !toast_msg.empty()) {
            draw_text(ren, 16, 442, fit_str(toast_msg, 38), green, 2);
        } else {
            draw_text(ren, 14, 434, "D-Pad: Ajustar | L1/R1: Preset | L2/R2: Transp", muted, 1);
            draw_text(ren, 14, 452, "Y: SF2 | X: MIDI Panic | START+SELECT: Salir", muted, 1);
        }

        SDL_RenderPresent(ren);
    }

    cfg.sf2_path = synth.current_sf2_path();
    cfg.preset_idx = synth.current_preset_idx();
    cfg.volume = synth.volume();
    cfg.reverb = synth.reverb();
    cfg.vel_gamma = synth.vel_gamma();
    cfg.vel_mode = static_cast<int>(synth.vel_mode());
    cfg.transpose = synth.transpose();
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
