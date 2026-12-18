#pragma once
#include <fluidsynth.h>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

struct SfPreset {
    int bank;
    int program;
    std::string name;
};

enum class VelCurveMode {
    Gamma = 0, // Curva continua por exponente (0.4 .. 2.4)
    Fixed100,
    Fixed127
};

class SynthEngine {
public:
    SynthEngine();
    ~SynthEngine();

    bool init(double sample_rate = 48000.0);
    bool load_soundfont(const std::string& path);
    void select_preset(int index);

    void set_volume(float vol);           // 0.0f .. 1.5f
    void set_reverb(float level);         // 0.0f .. 1.0f
    void set_vel_gamma(float gamma);      // 0.4f .. 2.4f
    void set_vel_mode(VelCurveMode mode);
    void set_transpose(int semitones);    // -24 .. +24
    void set_omni(bool omni);
    void set_midi_channel(int ch);        // 0..15 si omni == false

    float volume() const { return volume_.load(); }
    float reverb() const { return reverb_.load(); }
    float vel_gamma() const { return vel_gamma_.load(); }
    VelCurveMode vel_mode() const { return static_cast<VelCurveMode>(vel_mode_.load()); }
    int transpose() const { return transpose_.load(); }
    bool omni() const { return omni_.load(); }
    int midi_channel() const { return midi_channel_.load(); }

    void note_on(int ch, int key, int vel);
    void note_off(int ch, int key);
    void control_change(int ch, int cc, int val);
    void pitch_bend(int ch, int val14); // 0..16383
    void panic();

    void render(float* interleaved_stereo, int frames);

    int map_velocity(int vel) const;
    float peak_level() const { return peak_level_.load(); }
    bool sustain_on() const { return sustain_on_.load(); }
    bool key_active(int key) const {
        return (key >= 0 && key < 128) ? key_visual_[key].load() : false;
    }

    const std::string& current_sf2_path() const { return current_sf2_path_; }
    const std::vector<SfPreset>& presets() const { return presets_; }
    int current_preset_idx() const { return current_preset_idx_; }
    int active_voices();

private:
    fluid_settings_t* settings_ = nullptr;
    fluid_synth_t* synth_ = nullptr;
    int sfont_id_ = FLUID_FAILED;
    std::string current_sf2_path_;
    std::vector<SfPreset> presets_;
    int current_preset_idx_ = -1;

    std::mutex mutex_;
    int8_t active_note_map_[16][128];
    std::atomic<bool> key_visual_[128];

    std::atomic<float> volume_{0.85f};
    std::atomic<float> reverb_{0.35f};
    std::atomic<float> vel_gamma_{1.0f};
    std::atomic<int> vel_mode_{0};
    std::atomic<int> transpose_{0};
    std::atomic<bool> omni_{true};
    std::atomic<int> midi_channel_{0};
    std::atomic<float> peak_level_{0.0f};
    std::atomic<bool> sustain_on_{false};
};
