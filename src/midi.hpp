#pragma once
#include "synth.hpp"
#include <alsa/asoundlib.h>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class MidiInput {
public:
    MidiInput(SynthEngine& synth);
    ~MidiInput();

    bool start();
    void stop();

    std::string status_text();
    bool has_device() const { return device_count_.load() > 0; }

private:
    void thread_loop();
    void scan_and_connect();

    SynthEngine& synth_;
    snd_seq_t* seq_ = nullptr;
    int port_ = -1;
    int client_id_ = -1;

    std::atomic<bool> running_{false};
    std::atomic<int> device_count_{0};
    std::thread worker_;

    std::mutex status_mutex_;
    std::string status_text_ = "Esperando teclado MIDI...";
};
