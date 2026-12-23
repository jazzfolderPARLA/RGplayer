#include "synth.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

SynthEngine::SynthEngine() {
    ev_queue_.reserve(256);
    ev_scratch_.reserve(256);
    for (int c = 0; c < 16; ++c)
        for (int k = 0; k < 128; ++k)
            active_note_map_[c][k] = -1;
    for (int k = 0; k < 128; ++k)
        key_visual_[k].store(false);
}

SynthEngine::~SynthEngine() {
    std::lock_guard<std::mutex> lock(synth_mutex_);
    if (synth_) delete_fluid_synth(synth_);
    if (settings_) delete_fluid_settings(settings_);
}

bool SynthEngine::init(double sample_rate) {
    sample_rate_ = sample_rate;
    settings_ = new_fluid_settings();
    if (!settings_) return false;

    fluid_settings_setnum(settings_, "synth.sample-rate", sample_rate);
    fluid_settings_setint(settings_, "synth.polyphony", 64);
    fluid_settings_setint(settings_, "synth.cpu-cores", 2);
    fluid_settings_setint(settings_, "synth.chorus.active", 0);
    fluid_settings_setint(settings_, "synth.reverb.active", 1);

    synth_ = new_fluid_synth(settings_);
    if (!synth_) return false;

    fluid_synth_set_gain(synth_, volume_.load());
    float rev = reverb_.load();
    fluid_synth_reverb_on(synth_, -1, rev > 0.005f ? 1 : 0);
    fluid_synth_set_reverb_group_roomsize(synth_, -1, 0.62);
    fluid_synth_set_reverb_group_damp(synth_, -1, 0.45);
    fluid_synth_set_reverb_group_width(synth_, -1, 0.85);
    fluid_synth_set_reverb_group_level(synth_, -1, static_cast<double>(rev));
    return true;
}

bool SynthEngine::load_soundfont(const std::string& path) {
    std::lock_guard<std::mutex> lock(synth_mutex_);
    if (!synth_) return false;

    fluid_synth_all_sounds_off(synth_, -1);
    for (int c = 0; c < 16; ++c)
        for (int k = 0; k < 128; ++k)
            active_note_map_[c][k] = -1;
    for (int k = 0; k < 128; ++k)
        key_visual_[k].store(false);

    if (sfont_id_ != FLUID_FAILED) {
        fluid_synth_sfunload(synth_, sfont_id_, 1);
        sfont_id_ = FLUID_FAILED;
    }

    presets_.clear();
    current_preset_idx_.store(-1);

    int id = fluid_synth_sfload(synth_, path.c_str(), 1);
    if (id == FLUID_FAILED) return false;

    sfont_id_ = id;
    current_sf2_path_ = path;

    fluid_sfont_t* sf = fluid_synth_get_sfont_by_id(synth_, sfont_id_);
    if (sf) {
        fluid_sfont_iteration_start(sf);
        fluid_preset_t* p = nullptr;
        while ((p = fluid_sfont_iteration_next(sf)) != nullptr) {
            SfPreset sp;
            sp.bank = fluid_preset_get_banknum(p);
            sp.program = fluid_preset_get_num(p);
            const char* nm = fluid_preset_get_name(p);
            sp.name = nm ? nm : "Preset";
            presets_.push_back(sp);
        }
        std::sort(presets_.begin(), presets_.end(), [](const SfPreset& a, const SfPreset& b) {
            if (a.bank != b.bank) return a.bank < b.bank;
            return a.program < b.program;
        });
    }

    if (!presets_.empty()) {
        current_preset_idx_.store(0);
        const auto& pr = presets_[0];
        for (int c = 0; c < 16; ++c) {
            fluid_synth_program_select(synth_, c, sfont_id_, pr.bank, pr.program);
        }
    }
    return true;
}

void SynthEngine::push_ev(const SynthEv& ev) {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    if (ev_queue_.size() < 512) ev_queue_.push_back(ev);
}

void SynthEngine::select_preset(int index) {
    if (presets_.empty()) return;
    int sz = static_cast<int>(presets_.size());
    if (index < 0) index = sz - 1;
    if (index >= sz) index = 0;
    current_preset_idx_.store(index);
    push_ev({EvType::SetPreset, index, 0, 0, 0.0f});
}

void SynthEngine::set_volume(float vol) {
    vol = std::clamp(vol, 0.0f, 1.5f);
    volume_.store(vol);
    push_ev({EvType::SetVol, 0, 0, 0, vol});
}

void SynthEngine::set_reverb(float level) {
    level = std::clamp(level, 0.0f, 1.0f);
    reverb_.store(level);
    push_ev({EvType::SetRev, 0, 0, 0, level});
}

void SynthEngine::set_vel_gamma(float gamma) {
    vel_gamma_.store(std::clamp(gamma, 0.4f, 2.4f));
}

void SynthEngine::set_vel_mode(VelCurveMode mode) {
    vel_mode_.store(static_cast<int>(mode));
}

void SynthEngine::set_vel_min(int vmin) {
    vmin = std::clamp(vmin, 1, 127);
    vel_min_.store(vmin);
    if (vmin > vel_max_.load()) vel_max_.store(vmin);
}

void SynthEngine::set_vel_max(int vmax) {
    vmax = std::clamp(vmax, 1, 127);
    vel_max_.store(vmax);
    if (vmax < vel_min_.load()) vel_min_.store(vmax);
}

void SynthEngine::set_transpose(int semitones) {
    transpose_.store(std::clamp(semitones, -24, 24));
}

void SynthEngine::set_sustain_invert(bool inv) {
    sustain_invert_.store(inv);
    sustain_on_.store(false);
    for (int c = 0; c < 16; ++c) {
        push_ev({EvType::CC, c, 64, 0, 0.0f});
    }
}

void SynthEngine::set_omni(bool omni) { omni_.store(omni); }
void SynthEngine::set_midi_channel(int ch) { midi_channel_.store(std::clamp(ch, 0, 15)); }

int SynthEngine::map_velocity(int vel) const {
    if (vel <= 0) return 0;
    int vmin = vel_min_.load();
    int vmax = vel_max_.load();
    if (vmin > vmax) std::swap(vmin, vmax);

    VelCurveMode mode = vel_mode();
    if (mode == VelCurveMode::Fixed100) return std::clamp(100, vmin, vmax);
    if (mode == VelCurveMode::Fixed127) return std::clamp(127, vmin, vmax);

    float x = (std::clamp(vel, 1, 127) - 1) / 126.0f;
    float y = std::pow(x, vel_gamma_.load());
    int out = static_cast<int>(std::lround(vmin + y * static_cast<float>(vmax - vmin)));
    return std::clamp(out, 1, 127);
}

void SynthEngine::note_on(int ch, int key, int vel) {
    if (ch < 0 || ch >= 16 || key < 0 || key >= 128) return;
    if (!omni_.load() && ch != midi_channel_.load()) return;
    if (vel <= 0) {
        push_ev({EvType::NoteOff, ch, key, 0, 0.0f});
    } else {
        push_ev({EvType::NoteOn, ch, key, vel, 0.0f});
    }
}

void SynthEngine::note_off(int ch, int key) {
    if (ch < 0 || ch >= 16 || key < 0 || key >= 128) return;
    push_ev({EvType::NoteOff, ch, key, 0, 0.0f});
}

void SynthEngine::control_change(int ch, int cc, int val) {
    if (ch < 0 || ch >= 16) return;
    if (!omni_.load() && ch != midi_channel_.load()) return;
    if (cc == 64 && sustain_invert_.load()) val = 127 - std::clamp(val, 0, 127);
    push_ev({EvType::CC, ch, cc, val, 0.0f});
}

void SynthEngine::pitch_bend(int ch, int val14) {
    if (ch < 0 || ch >= 16) return;
    if (!omni_.load() && ch != midi_channel_.load()) return;
    push_ev({EvType::PitchBend, ch, val14, 0, 0.0f});
}

void SynthEngine::panic() {
    push_ev({EvType::Panic, 0, 0, 0, 0.0f});
}

void SynthEngine::apply_ev_locked(const SynthEv& ev) {
    switch (ev.type) {
        case EvType::NoteOn: {
            int ch = ev.a, key = ev.b, vel = ev.c;
            int mapped_vel = map_velocity(vel);
            int transposed = std::clamp(key + transpose_.load(), 0, 127);
            if (active_note_map_[ch][key] != -1) {
                fluid_synth_noteoff(synth_, ch, active_note_map_[ch][key]);
                key_visual_[active_note_map_[ch][key]].store(false);
            }
            active_note_map_[ch][key] = static_cast<int8_t>(transposed);
            key_visual_[transposed].store(true);
            fluid_synth_noteon(synth_, ch, transposed, mapped_vel);
            break;
        }
        case EvType::NoteOff: {
            int ch = ev.a, key = ev.b;
            int8_t target = active_note_map_[ch][key];
            if (target != -1) {
                fluid_synth_noteoff(synth_, ch, target);
                key_visual_[target].store(false);
                active_note_map_[ch][key] = -1;
            }
            break;
        }
        case EvType::CC: {
            if (ev.b == 64) sustain_on_.store(ev.c >= 64);
            fluid_synth_cc(synth_, ev.a, ev.b, ev.c);
            break;
        }
        case EvType::PitchBend:
            fluid_synth_pitch_bend(synth_, ev.a, std::clamp(ev.b, 0, 16383));
            break;
        case EvType::Panic:
            fluid_synth_all_notes_off(synth_, -1);
            fluid_synth_all_sounds_off(synth_, -1);
            for (int c = 0; c < 16; ++c) {
                fluid_synth_cc(synth_, c, 64, 0);
                fluid_synth_cc(synth_, c, 1, 0);
                fluid_synth_pitch_bend(synth_, c, 8192);
                for (int k = 0; k < 128; ++k) active_note_map_[c][k] = -1;
            }
            for (int k = 0; k < 128; ++k) key_visual_[k].store(false);
            sustain_on_.store(false);
            break;
        case EvType::SetVol:
            fluid_synth_set_gain(synth_, ev.f);
            break;
        case EvType::SetRev:
            fluid_synth_reverb_on(synth_, -1, ev.f > 0.005f ? 1 : 0);
            fluid_synth_set_reverb_group_roomsize(synth_, -1, 0.62);
            fluid_synth_set_reverb_group_damp(synth_, -1, 0.45);
            fluid_synth_set_reverb_group_width(synth_, -1, 0.85);
            fluid_synth_set_reverb_group_level(synth_, -1, static_cast<double>(ev.f));
            break;
        case EvType::SetPreset:
            if (sfont_id_ != FLUID_FAILED && ev.a >= 0 && ev.a < static_cast<int>(presets_.size())) {
                const auto& pr = presets_[ev.a];
                for (int c = 0; c < 16; ++c) {
                    fluid_synth_program_select(synth_, c, sfont_id_, pr.bank, pr.program);
                }
            }
            break;
    }
}

void SynthEngine::render(float* interleaved_stereo, int frames) {
    auto t0 = std::chrono::steady_clock::now();

    std::unique_lock<std::mutex> lock(synth_mutex_, std::try_to_lock);
    if (!lock.owns_lock() || !synth_) {
        std::memset(interleaved_stereo, 0, frames * 2 * sizeof(float));
        return;
    }

    ev_scratch_.clear();
    {
        std::lock_guard<std::mutex> ql(queue_mutex_);
        ev_scratch_.swap(ev_queue_);
    }
    for (const auto& ev : ev_scratch_) {
        apply_ev_locked(ev);
    }

    fluid_synth_write_float(synth_, frames,
                            interleaved_stereo, 0, 2,
                            interleaved_stereo, 1, 2);

    float peak = 0.0f;
    const int total = frames * 2;
    for (int i = 0; i < total; ++i) {
        float s = std::tanh(interleaved_stereo[i]);
        interleaved_stereo[i] = s;
        float a = std::fabs(s);
        if (a > peak) peak = a;
    }
    float prev = peak_level_.load();
    peak_level_.store(std::max(peak, prev * 0.85f));
    active_voices_.store(fluid_synth_get_active_voice_count(synth_));

    auto t1 = std::chrono::steady_clock::now();
    double us = std::chrono::duration<double, std::micro>(t1 - t0).count();
    double budget_us = (static_cast<double>(frames) / sample_rate_) * 1e6;
    int pct = static_cast<int>(std::lround((us / budget_us) * 100.0));
    int prev_dsp = dsp_load_.load();
    dsp_load_.store((prev_dsp * 3 + std::clamp(pct, 0, 999)) / 4);
    if (pct >= 100) xruns_.fetch_add(1);
}
