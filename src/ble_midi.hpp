#pragma once
#include "synth.hpp"
#include <gio/gio.h>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct BleDevice {
    std::string path;
    std::string name;
    std::string address;
    bool connected = false;
    bool has_midi_uuid = false;
};

class BleMidi {
public:
    BleMidi(SynthEngine& synth);
    ~BleMidi();

    void start();
    void stop();

    void start_scan();
    void stop_scan();
    void connect_device(const std::string& path);
    void disconnect_device();

    std::vector<BleDevice> devices();
    std::string status_text();
    bool is_connected() const { return connected_.load(); }
    bool is_scanning() const { return scanning_.load(); }

private:
    enum class CmdType { Scan, StopScan, Connect, Disconnect };
    struct Cmd {
        CmdType type;
        std::string path;
    };

    void worker_loop();
    void process_commands();
    void refresh_devices(bool auto_attach);
    void do_start_scan();
    void do_stop_scan();
    void do_connect(const std::string& dev_path);
    void do_disconnect();
    void attach_characteristic(const std::string& dev_path, const std::string& dev_name, const std::string& char_path);
    void detach_characteristic();

    void parse_ble_midi(const uint8_t* data, size_t len);
    void dispatch_midi(uint8_t status, uint8_t d1, uint8_t d2);

    static gboolean on_tick(gpointer user_data);
    static void on_properties_changed(GDBusConnection* conn,
                                      const gchar* sender,
                                      const gchar* obj_path,
                                      const gchar* iface,
                                      const gchar* signal_name,
                                      GVariant* params,
                                      gpointer user_data);

    SynthEngine& synth_;
    GDBusConnection* bus_ = nullptr;
    GMainLoop* loop_ = nullptr;
    guint tick_id_ = 0;
    guint sub_char_id_ = 0;
    guint sub_dev_id_ = 0;

    std::thread worker_;
    std::atomic<bool> running_{false};
    std::atomic<bool> connected_{false};
    std::atomic<bool> scanning_{false};

    std::mutex cmd_mutex_;
    std::vector<Cmd> cmds_;

    std::mutex state_mutex_;
    std::vector<BleDevice> devices_;
    std::string status_text_ = "BT: Desconectado";
    std::string active_dev_path_;
    std::string active_char_path_;

    // Estado del parser BLE-MIDI 1.0
    uint8_t running_status_ = 0;
    uint8_t data_buf_[2] = {0, 0};
    int data_len_ = 0;
    int expected_data_ = 0;
    bool in_sysex_ = false;
};
