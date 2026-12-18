#include "midi.hpp"
#include <poll.h>
#include <cstring>

MidiInput::MidiInput(SynthEngine& synth) : synth_(synth) {}

MidiInput::~MidiInput() {
    stop();
}

bool MidiInput::start() {
    if (snd_seq_open(&seq_, "default", SND_SEQ_OPEN_INPUT, 0) < 0) {
        std::lock_guard<std::mutex> lock(status_mutex_);
        status_text_ = "Error abriendo ALSA Sequencer";
        return false;
    }

    snd_seq_set_client_name(seq_, "RGplayer");
    client_id_ = snd_seq_client_id(seq_);

    port_ = snd_seq_create_simple_port(
        seq_, "MIDI In",
        SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE,
        SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);

    if (port_ < 0) {
        snd_seq_close(seq_);
        seq_ = nullptr;
        return false;
    }

    // Escuchar eventos de conexion/desconexion USB MIDI (hot-plug)
    snd_seq_connect_from(seq_, port_, SND_SEQ_CLIENT_SYSTEM, SND_SEQ_PORT_SYSTEM_ANNOUNCE);
    scan_and_connect();

    running_.store(true);
    worker_ = std::thread(&MidiInput::thread_loop, this);
    return true;
}

void MidiInput::stop() {
    running_.store(false);
    if (worker_.joinable()) worker_.join();
    if (seq_) {
        snd_seq_close(seq_);
        seq_ = nullptr;
    }
}

std::string MidiInput::status_text() {
    std::lock_guard<std::mutex> lock(status_mutex_);
    return status_text_;
}

void MidiInput::scan_and_connect() {
    if (!seq_) return;

    snd_seq_client_info_t* cinfo;
    snd_seq_port_info_t* pinfo;
    snd_seq_client_info_alloca(&cinfo);
    snd_seq_port_info_alloca(&pinfo);

    snd_seq_client_info_set_client(cinfo, -1);
    int connected = 0;
    std::string first_name;

    while (snd_seq_query_next_client(seq_, cinfo) >= 0) {
        int cid = snd_seq_client_info_get_client(cinfo);
        if (cid == client_id_ || cid == SND_SEQ_CLIENT_SYSTEM) continue;

        const char* cname = snd_seq_client_info_get_name(cinfo);
        if (cname && std::strncmp(cname, "Midi Through", 12) == 0) continue;

        snd_seq_port_info_set_client(pinfo, cid);
        snd_seq_port_info_set_port(pinfo, -1);

        while (snd_seq_query_next_port(seq_, pinfo) >= 0) {
            unsigned int caps = snd_seq_port_info_get_capability(pinfo);
            unsigned int needed = SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ;
            if ((caps & needed) == needed) {
                int pid = snd_seq_port_info_get_port(pinfo);
                snd_seq_connect_from(seq_, port_, cid, pid);
                if (first_name.empty()) {
                    first_name = cname ? cname : "Teclado MIDI";
                }
                ++connected;
            }
        }
    }

    device_count_.store(connected);
    std::lock_guard<std::mutex> lock(status_mutex_);
    if (connected > 0) {
        status_text_ = first_name;
    } else {
        status_text_ = "Esperando teclado MIDI (OTG)...";
    }
}

void MidiInput::thread_loop() {
    int npfds = snd_seq_poll_descriptors_count(seq_, POLLIN);
    std::vector<pollfd> pfds(npfds);
    int idle_ticks = 0;

    while (running_.load()) {
        snd_seq_poll_descriptors(seq_, pfds.data(), npfds, POLLIN);
        int ret = poll(pfds.data(), npfds, 100);

        if (ret > 0) {
            snd_seq_event_t* ev = nullptr;
            while (snd_seq_event_input_pending(seq_, 1) > 0) {
                if (snd_seq_event_input(seq_, &ev) < 0 || !ev) break;

                switch (ev->type) {
                    case SND_SEQ_EVENT_NOTEON:
                        synth_.note_on(ev->data.note.channel, ev->data.note.note, ev->data.note.velocity);
                        break;
                    case SND_SEQ_EVENT_NOTEOFF:
                        synth_.note_off(ev->data.note.channel, ev->data.note.note);
                        break;
                    case SND_SEQ_EVENT_CONTROLLER:
                        synth_.control_change(ev->data.control.channel, ev->data.control.param, ev->data.control.value);
                        break;
                    case SND_SEQ_EVENT_PITCHBEND:
                        synth_.pitch_bend(ev->data.control.channel, ev->data.control.value + 8192);
                        break;
                    case SND_SEQ_EVENT_PORT_START:
                    case SND_SEQ_EVENT_PORT_EXIT:
                    case SND_SEQ_EVENT_CLIENT_START:
                    case SND_SEQ_EVENT_CLIENT_EXIT:
                        scan_and_connect();
                        break;
                    default:
                        break;
                }
            }
            idle_ticks = 0;
        } else {
            // Re-escaneo suave cada ~2 s por si algun driver USB tarda en registrar
            if (++idle_ticks >= 20) {
                idle_ticks = 0;
                scan_and_connect();
            }
        }
    }
}
