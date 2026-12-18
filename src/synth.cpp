#include "synth.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>

SynthEngine::SynthEngine() {
    for (int c = 0; c < 16; ++c)
        for (int k = 0; k < 128; ++k)
            active_note_map_[c][k] = -1;
    for (int k = 0; k < 128; ++k)
        key_visual_[k].store(false);
}

SynthEngine::~SynthEngine() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (synth_) delete_fluid_synth(synth_);
    if (settings_) delete_fluid_settings(settings_);
}

bool SynthEngine::init(double sample_rate) {
    settings_ = new_fluid_settings();
    if (!settings_) return false;

    fluid_settings_setnum(settings_, "synth.sample-rate", sample_rate);
    fluid_settings_setint(settings_, "synth.polyphony", 64);
    fluid_settings_setint(settings_, "synth.cpu-cores", 1);
    fluid_settings_setint(settings_, "synth.chorus.active", 0);
    fluid_settings_setint(settings_, "synth.reverb.active", 1);

    synth_ = new_fluid_synth(settings_);
    if (!synth_) return false;

    set_volume(volume_.load());
    set_reverb(reverb_.load());
    return true;
}

bool SynthEngine::load_soundfont(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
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
    current_preset_idx_ = -1;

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
        current_preset_idx_ = 0;
        const auto& pr = presets_[0];
        for (int c = 0; c < 16; ++c) {
            fluid_synth_program_select(synth_, c, sfont_id_, pr.bank, pr.program);
        }
    }
    return true;
}

void SynthEngine::select_preset(int index) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!synth_ || sfont_id_ == FLUID_FAILED || presets_.empty()) return;
    if (index < 0) index = static_cast<int>(presets_.size()) - 1;
    if (index >= static_cast<int>(presets_.size())) index = 0;

    current_preset_idx_ = index;
    const auto& pr = presets_[index];
    for (int c = 0; c < 16; ++c) {
        fluid_synth_program_select(synth_, c, sfont_id_, pr.bank, pr.program);
    }
}

void SynthEngine::set_volume(float vol) {
    vol = std::clamp(vol, 0.0f, 1.5f);
    volume_.store(vol);
    std::lock_guard<std::mutex> lock(mutex_);
    if (synth_) fluid_synth_set_gain(synth_, vol);
}

void SynthEngine::set_reverb(float level) {
    level = std::clamp(level, 0.0f, 1.0f);
    reverb_.store(level);
    std::lock_guard<std::mutex> lock(mutex_);
    if (!synth_) return;
    fluid_synth_reverb_on(synth_, -1, level > 0.005f ? 1 : 0);
    fluid_synth_set_reverb_group_roomsize(synth_, -1, 0.62);
    fluid_synth_set_reverb_group_damping(synth_, -1, 0.45);
    fluid_synth_set_reverb_group_width(synth_, -1, 0.85);
    fluid_synth_set_reverb_group_level(synth_, -1, static_cast<double>(level));
}

void SynthEngine::set_vel_gamma(float gamma) {
    vel_gamma_.store(std::clamp(gamma, 0.4f, 2.4f));
}

void SynthEngine::set_vel_mode(VelCurveMode mode) {
    vel_mode_.store(static_cast<int>(mode));
}

void SynthEngine::set_transpose(int semitones) {
    transpose_.store(std::clamp(semitones, -24, 24));
}

void SynthEngine::set_omni(bool omni) { omni_.store(omni); }
void SynthEngine::set_midi_channel(int ch) { midi_channel_.store(std::clamp(ch, 0, 15)); }

int SynthEngine::map_velocity(int vel) const {
    if (vel <= 0) return 0;
    VelCurveMode mode = vel_mode();
    if (mode == VelCurveMode::Fixed100) return 100;
    if (mode == VelCurveMode::Fixed127) return 127;

    float x = std::clamp(vel, 1, 127) / 127.0f;
    float y = std::pow(x, vel_gamma_.load());
    int out = static_cast<int>(std::lround(y * 126.0f)) + 1;
    return std::clamp(out, 1, 127);
}

void SynthEngine::note_on(int ch, int key, int vel) {
    if (ch < 0 || ch >= 16 || key < 0 || key >= 128) return;
    if (!omni_.load() && ch != midi_channel_.load()) return;

    if (vel <= 0) {
        note_off(ch, key);
        return;
    }

    int mapped_vel = map_velocity(vel);
    int transposed = std::clamp(key + transpose_.load(), 0, 127);

    std::lock_guard<std::mutex> lock(mutex_);
    if (!synth_) return;

    // Si habia otra nota colgada en esa tecla fisica, apagarla antes
    if (active_note_map_[ch][key] != -1) {
        fluid_synth_noteoff(synth_, ch, active_note_map_[ch][key]);
    }
    active_note_map_[ch][key] = static_cast<int8_t>(transposed);
    key_visual_[transposed].store(true);
    fluid_synth_noteon(synth_, ch, transposed, mapped_vel);
}

void SynthEngine::note_off(int ch, int key) {
    if (ch < 0 || ch >= 16 || key < 0 || key >= 128) return;

    std::lock_guard<std::mutex> lock(mutex_);
    if (!synth_) return;

    int8_t target = active_note_map_[ch][key];
    if (target != -1) {
        fluid_synth_noteoff(synth_, ch, target);
        key_visual_[target].store(false);
        active_note_map_[ch][key] = -1;
    }
}

void SynthEngine::control_change(int ch, int cc, int val) {
    if (ch < 0 || ch >= 16) return;
    if (!omni_.load() && ch != midi_channel_.load()) return;
    if (cc == 64) sustain_on_.store(val >= 64);

    std::lock_guard<std::mutex> lock(mutex_);
    if (synth_) fluid_synth_cc(synth_, ch, cc, val);
}

void SynthEngine::pitch_bend(int ch, int val14) {
    if (ch < 0 || ch >= 16) return;
    if (!omni_.load() && ch != midi_channel_.load()) return;

    std::lock_guard<std::mutex> lock(mutex_);
    if (synth_) fluid_synth_pitch_bend(synth_, ch, std::clamp(val14, 0, 16383));
}

void SynthEngine::panic() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!synth_) return;
    fluid_synth_all_notes_off(synth_, -1);
    fluid_synth_all_sounds_off(synth_, -1);
    for (int c = 0; c < 16; ++c) {
        fluid_synth_cc(synth_, c, 64, 0);
        for (int k = 0; k < 128; ++k) active_note_map_[c][k] = -1;
    }
    for (int k = 0; k < 128; ++k) key_visual_[k].store(false);
    sustain_on_.store(false);
}

void SynthEngine::render(float* interleaved_stereo, int frames) {
    std::unique_lock<std::mutex> lock(mutex_, std::try_to_lock);
    if (!lock.owns_lock() || !synth_) {
        std::memset(interleaved_stereo, 0, frames * 2 * sizeof(float));
        return;
    }

    fluid_synth_write_float(synth_, frames,
                            interleaved_stereo, 0, 2,
                            interleaved_stereo, 1, 2);

    // Limitador suave tanh + medidor pico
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
}

int SynthEngine::active_voices() {
    std::unique_lock<std::mutex> lock(mutex_, std::try_to_lock);
    if (!lock.owns_lock() || !synth_) return 0;
    return fluid_synth_get_active_voice_count(synth_);
}
