#pragma once
#include <string>

struct AppConfig {
    std::string sf2_path;
    int preset_idx = 0;
    float volume = 0.85f;
    float reverb = 0.35f;
    float vel_gamma = 1.0f;
    int vel_mode = 0;
    int vel_min = 1;
    int vel_max = 127;
    int transpose = 0;
    int buffer_samples = 256;
    bool sustain_invert = false;
};

AppConfig load_config(const std::string& path);
void save_config(const std::string& path, const AppConfig& cfg);
