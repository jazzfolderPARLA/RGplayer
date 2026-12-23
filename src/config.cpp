#include "config.hpp"
#include <fstream>

AppConfig load_config(const std::string& path) {
    AppConfig cfg;
    std::ifstream in(path);
    if (!in.is_open()) return cfg;

    std::string line;
    while (std::getline(in, line)) {
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq);
        std::string v = line.substr(eq + 1);
        try {
            if (k == "sf2_path") cfg.sf2_path = v;
            else if (k == "preset_idx") cfg.preset_idx = std::stoi(v);
            else if (k == "volume") cfg.volume = std::stof(v);
            else if (k == "reverb") cfg.reverb = std::stof(v);
            else if (k == "vel_gamma") cfg.vel_gamma = std::stof(v);
            else if (k == "vel_mode") cfg.vel_mode = std::stoi(v);
            else if (k == "vel_min") cfg.vel_min = std::stoi(v);
            else if (k == "vel_max") cfg.vel_max = std::stoi(v);
            else if (k == "transpose") cfg.transpose = std::stoi(v);
            else if (k == "buffer_samples") cfg.buffer_samples = std::stoi(v);
            else if (k == "sustain_invert") cfg.sustain_invert = (std::stoi(v) != 0);
        } catch (...) {}
    }
    return cfg;
}

void save_config(const std::string& path, const AppConfig& cfg) {
    std::ofstream out(path);
    if (!out.is_open()) return;
    out << "sf2_path=" << cfg.sf2_path << "\n";
    out << "preset_idx=" << cfg.preset_idx << "\n";
    out << "volume=" << cfg.volume << "\n";
    out << "reverb=" << cfg.reverb << "\n";
    out << "vel_gamma=" << cfg.vel_gamma << "\n";
    out << "vel_mode=" << cfg.vel_mode << "\n";
    out << "vel_min=" << cfg.vel_min << "\n";
    out << "vel_max=" << cfg.vel_max << "\n";
    out << "transpose=" << cfg.transpose << "\n";
    out << "buffer_samples=" << cfg.buffer_samples << "\n";
    out << "sustain_invert=" << (cfg.sustain_invert ? 1 : 0) << "\n";
}
