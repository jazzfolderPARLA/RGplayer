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
    Gamma = 0,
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
    void set_vel_min(int vmin);           // 1 .. 127
    void set_vel_max(int vmax);           // 1 .. 127
    void set_transpose(int semitones);    // -24 .. +24
    void set_sustain_invert(bool inv);
    void set_omni(bool omni);
    void set_midi_channel(int ch);

    float volume() const { return volume_.load(); }
    float reverb() const { return reverb_.load(); }
    float vel_gamma() const { return vel_gamma_.load(); }
    VelCurveMode vel_mode() const { return static_cast<VelCurveMode>(vel_mode_.load()); }
    int vel_min() const { return vel_min_.load(); }
    int vel_max() const { return vel_max_.load(); }
    int transpose() const { return transpose_.load(); }
    bool sustain_invert() const { return sustain_invert_.load(); }
    bool omni() const { return omni_.load(); }
    int midi_channel() const { return midi_channel_.load(); }

    void note_on(int ch, int key, int vel);
    void note_off(int ch, int key);
    void control_change(int ch, int cc, int val);
    void pitch_bend(int ch, int val14);
    void panic();

    void render(float* interleaved_stereo, int frames);

    int map_velocity(int vel) const;
    float peak_level() const { return peak_level_.load(); }
    bool sustain_on() const { return sustain_on_.load(); }
    int active_voices() const { return active_voices_.load(); }
    int dsp_load_pct() const { return dsp_load_.load(); }
    int xruns() const { return xruns_.load(); }
    void reset_xruns() { xruns_.store(0); }

    bool key_active(int key) const {
        return (key >= 0 && key < 128) ? key_visual_[key].load() : false;
    }

    const std::string& current_sf2_path() const { return current_sf2_path_; }
    const std::vector<SfPreset>& presets() const { return presets_; }
    int current_preset_idx() const { return current_preset_idx_.load(); }

private:
    enum class EvType { NoteOn, NoteOff, CC, PitchBend, Panic, SetVol, SetRev, SetPreset };
    struct SynthEv {
        EvType type;
        int a = 0;
        int b = 0;
        int c = 0;
        float f = 0.0f;
    };

    void push_ev(const SynthEv& ev);
    void apply_ev_locked(const SynthEv& ev);

    fluid_settings_t* settings_ = nullptr;
    fluid_synth_t* synth_ = nullptr;
    double sample_rate_ = 48000.0;
    int sfont_id_ = FLUID_FAILED;
    std::string current_sf2_path_;
    std::vector<SfPreset> presets_;
    std::atomic<int> current_preset_idx_{-1};

    std::mutex synth_mutex_;
    std::mutex queue_mutex_;
    std::vector<SynthEv> ev_queue_;
    std::vector<SynthEv> ev_scratch_;

    int8_t active_note_map_[16][128];
    std::atomic<bool> key_visual_[128];

    std::atomic<float> volume_{0.85f};
    std::atomic<float> reverb_{0.35f};
    std::atomic<float> vel_gamma_{1.0f};
    std::atomic<int> vel_mode_{0};
    std::atomic<int> vel_min_{1};
    std::atomic<int> vel_max_{127};
    std::atomic<int> transpose_{0};
    std::atomic<bool> sustain_invert_{false};
    std::atomic<bool> omni_{true};
    std::atomic<int> midi_channel_{0};
    std::atomic<float> peak_level_{0.0f};
    std::atomic<bool> sustain_on_{false};
    std::atomic<int> active_voices_{0};
    std::atomic<int> dsp_load_{0};
    std::atomic<int> xruns_{0};
};
