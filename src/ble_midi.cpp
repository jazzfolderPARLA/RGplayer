#include "ble_midi.hpp"
#include <algorithm>
#include <cctype>
#include <cstdio>

static const char* BLE_MIDI_SERVICE_UUID = "03b80e5a-ede8-4b33-a751-6ce34ec4c700";
static const char* BLE_MIDI_CHAR_UUID    = "7772e5db-3868-4112-a1a9-f2669d106bf3";

static std::string to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
    return s;
}

BleMidi::BleMidi(SynthEngine& synth) : synth_(synth) {}

BleMidi::~BleMidi() {
    stop();
}

void BleMidi::start() {
    if (running_.load()) return;
    running_.store(true);
    worker_ = std::thread(&BleMidi::worker_loop, this);
}

void BleMidi::stop() {
    if (!running_.load()) return;
    running_.store(false);
    if (loop_) g_main_loop_quit(loop_);
    if (worker_.joinable()) worker_.join();
}

void BleMidi::start_scan() {
    std::lock_guard<std::mutex> lock(cmd_mutex_);
    cmds_.push_back({CmdType::Scan, ""});
}

void BleMidi::stop_scan() {
    std::lock_guard<std::mutex> lock(cmd_mutex_);
    cmds_.push_back({CmdType::StopScan, ""});
}

void BleMidi::connect_device(const std::string& path) {
    std::lock_guard<std::mutex> lock(cmd_mutex_);
    cmds_.push_back({CmdType::Connect, path});
}

void BleMidi::disconnect_device() {
    std::lock_guard<std::mutex> lock(cmd_mutex_);
    cmds_.push_back({CmdType::Disconnect, ""});
}

std::vector<BleDevice> BleMidi::devices() {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return devices_;
}

std::string BleMidi::status_text() {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return status_text_;
}

void BleMidi::worker_loop() {
    GError* err = nullptr;
    bus_ = g_bus_get_sync(G_BUS_TYPE_SYSTEM, nullptr, &err);
    if (!bus_) {
        std::fprintf(stderr, "BleMidi: D-Bus error: %s\n", err ? err->message : "unknown");
        if (err) g_error_free(err);
        std::lock_guard<std::mutex> lock(state_mutex_);
        status_text_ = "BT: Sin D-Bus";
        return;
    }

    loop_ = g_main_loop_new(nullptr, FALSE);
    refresh_devices(true); // Si ya estaba emparejado/conectado en muOS, enganchar solo

    tick_id_ = g_timeout_add(250, &BleMidi::on_tick, this);
    g_main_loop_run(loop_);

    if (tick_id_) g_source_remove(tick_id_);
    do_stop_scan();
    detach_characteristic();
    g_main_loop_unref(loop_);
    loop_ = nullptr;
    g_object_unref(bus_);
    bus_ = nullptr;
}

gboolean BleMidi::on_tick(gpointer user_data) {
    auto* self = static_cast<BleMidi*>(user_data);
    if (!self->running_.load()) {
        if (self->loop_) g_main_loop_quit(self->loop_);
        return G_SOURCE_REMOVE;
    }
    self->process_commands();

    static int div = 0;
    if (++div >= 4) { // Cada 1 s refrescar lista si escanea o buscar ya conectados
        div = 0;
        if (self->scanning_.load() || !self->connected_.load()) {
            self->refresh_devices(!self->connected_.load());
        }
    }
    return G_SOURCE_CONTINUE;
}

void BleMidi::process_commands() {
    std::vector<Cmd> local;
    {
        std::lock_guard<std::mutex> lock(cmd_mutex_);
        local.swap(cmds_);
    }
    for (const auto& c : local) {
        switch (c.type) {
            case CmdType::Scan:       do_start_scan(); break;
            case CmdType::StopScan:   do_stop_scan(); break;
            case CmdType::Connect:    do_connect(c.path); break;
            case CmdType::Disconnect: do_disconnect(); break;
        }
    }
}

void BleMidi::do_start_scan() {
    if (!bus_) return;
    // Asegurar adaptador encendido
    GVariant* powered = g_variant_new_boolean(TRUE);
    GError* err = nullptr;
    GVariant* r0 = g_dbus_connection_call_sync(
        bus_, "org.bluez", "/org/bluez/hci0", "org.freedesktop.DBus.Properties", "Set",
        g_variant_new("(ssv)", "org.bluez.Adapter1", "Powered", powered),
        nullptr, G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, &err);
    if (r0) g_variant_unref(r0);
    if (err) { g_error_free(err); err = nullptr; }

    GVariantBuilder fb;
    g_variant_builder_init(&fb, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&fb, "{sv}", "Transport", g_variant_new_string("le"));
    GVariant* rf = g_dbus_connection_call_sync(
        bus_, "org.bluez", "/org/bluez/hci0", "org.bluez.Adapter1", "SetDiscoveryFilter",
        g_variant_new("(a{sv})", &fb),
        nullptr, G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, &err);
    if (rf) g_variant_unref(rf);
    if (err) { g_error_free(err); err = nullptr; }

    GVariant* rs = g_dbus_connection_call_sync(
        bus_, "org.bluez", "/org/bluez/hci0", "org.bluez.Adapter1", "StartDiscovery",
        nullptr, nullptr, G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, &err);
    if (rs) g_variant_unref(rs);
    if (err) {
        std::fprintf(stderr, "BleMidi StartDiscovery: %s\n", err->message);
        g_error_free(err);
    }
    scanning_.store(true);
    refresh_devices(false);
}

void BleMidi::do_stop_scan() {
    if (!bus_ || !scanning_.load()) return;
    GError* err = nullptr;
    GVariant* r = g_dbus_connection_call_sync(
        bus_, "org.bluez", "/org/bluez/hci0", "org.bluez.Adapter1", "StopDiscovery",
        nullptr, nullptr, G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, &err);
    if (r) g_variant_unref(r);
    if (err) g_error_free(err);
    scanning_.store(false);
}

void BleMidi::refresh_devices(bool auto_attach) {
    if (!bus_) return;
    GError* err = nullptr;
    GVariant* res = g_dbus_connection_call_sync(
        bus_, "org.bluez", "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects",
        nullptr, G_VARIANT_TYPE("(a{oa{sa{sv}}})"),
        G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, &err);
    if (!res) {
        if (err) g_error_free(err);
        return;
    }

    std::vector<BleDevice> found;
    std::string attach_dev, attach_name, attach_char;

    GVariant* objects = g_variant_get_child_value(res, 0);
    GVariantIter iter;
    g_variant_iter_init(&iter, objects);
    const gchar* obj_path = nullptr;
    GVariant* ifaces = nullptr;

    // Primera pasada: dispositivos Device1
    while (g_variant_iter_next(&iter, "{&o@a{sa{sv}}}", &obj_path, &ifaces)) {
        GVariant* dev_props = g_variant_lookup_value(ifaces, "org.bluez.Device1", G_VARIANT_TYPE("a{sv}"));
        if (dev_props) {
            BleDevice d;
            d.path = obj_path;
            const gchar* s = nullptr;
            if (g_variant_lookup(dev_props, "Address", "&s", &s)) d.address = s;
            if (g_variant_lookup(dev_props, "Name", "&s", &s)) d.name = s;
            else if (g_variant_lookup(dev_props, "Alias", "&s", &s)) d.name = s;
            gboolean conn = FALSE;
            g_variant_lookup(dev_props, "Connected", "b", &conn);
            d.connected = (conn != FALSE);

            GVariant* uuids = g_variant_lookup_value(dev_props, "UUIDs", G_VARIANT_TYPE("as"));
            if (uuids) {
                GVariantIter uiter;
                g_variant_iter_init(&uiter, uuids);
                const gchar* u = nullptr;
                while (g_variant_iter_next(&uiter, "&s", &u)) {
                    if (to_lower(u) == BLE_MIDI_SERVICE_UUID) {
                        d.has_midi_uuid = true;
                        break;
                    }
                }
                g_variant_unref(uuids);
            }

            if (d.has_midi_uuid || !d.name.empty()) {
                found.push_back(d);
            }
            g_variant_unref(dev_props);
        }
        g_variant_unref(ifaces);
    }

    // Segunda pasada: caracteristica BLE MIDI ya disponible en dispositivos conectados
    if (auto_attach) {
        GVariantIter iter2;
        g_variant_iter_init(&iter2, objects);
        while (g_variant_iter_next(&iter2, "{&o@a{sa{sv}}}", &obj_path, &ifaces)) {
            GVariant* ch_props = g_variant_lookup_value(ifaces, "org.bluez.GattCharacteristic1", G_VARIANT_TYPE("a{sv}"));
            if (ch_props) {
                const gchar* uuid = nullptr;
                if (g_variant_lookup(ch_props, "UUID", "&s", &uuid) && to_lower(uuid) == BLE_MIDI_CHAR_UUID) {
                    std::string cpath = obj_path;
                    for (const auto& d : found) {
                        if (d.connected && cpath.rfind(d.path + "/", 0) == 0) {
                            attach_dev = d.path;
                            attach_name = d.name.empty() ? d.address : d.name;
                            attach_char = cpath;
                            break;
                        }
                    }
                }
                g_variant_unref(ch_props);
            }
            g_variant_unref(ifaces);
            if (!attach_char.empty()) break;
        }
    }

    g_variant_unref(objects);
    g_variant_unref(res);

    std::sort(found.begin(), found.end(), [](const BleDevice& a, const BleDevice& b) {
        if (a.has_midi_uuid != b.has_midi_uuid) return a.has_midi_uuid > b.has_midi_uuid;
        if (a.connected != b.connected) return a.connected > b.connected;
        return a.name < b.name;
    });

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        devices_ = std::move(found);
    }

    if (!attach_char.empty() && !connected_.load()) {
        attach_characteristic(attach_dev, attach_name, attach_char);
    }
}

void BleMidi::do_connect(const std::string& dev_path) {
    if (!bus_) return;
    do_stop_scan();
    detach_characteristic();

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        status_text_ = "BT: Conectando...";
    }

    // Marcar Trusted = true
    GError* err = nullptr;
    GVariant* rt = g_dbus_connection_call_sync(
        bus_, "org.bluez", dev_path.c_str(), "org.freedesktop.DBus.Properties", "Set",
        g_variant_new("(ssv)", "org.bluez.Device1", "Trusted", g_variant_new_boolean(TRUE)),
        nullptr, G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, &err);
    if (rt) g_variant_unref(rt);
    if (err) { g_error_free(err); err = nullptr; }

    GVariant* rc = g_dbus_connection_call_sync(
        bus_, "org.bluez", dev_path.c_str(), "org.bluez.Device1", "Connect",
        nullptr, nullptr, G_DBUS_CALL_FLAGS_NONE, 12000, nullptr, &err);
    if (!rc) {
        std::fprintf(stderr, "BleMidi Connect error: %s\n", err ? err->message : "unknown");
        if (err) g_error_free(err);
        std::lock_guard<std::mutex> lock(state_mutex_);
        status_text_ = "BT: Error al conectar";
        return;
    }
    g_variant_unref(rc);

    // Esperar hasta ~4 s a que BlueZ resuelva los servicios GATT
    std::string char_path;
    std::string dev_name = dev_path;
    for (int tries = 0; tries < 20 && char_path.empty() && running_.load(); ++tries) {
        GVariant* res = g_dbus_connection_call_sync(
            bus_, "org.bluez", "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects",
            nullptr, G_VARIANT_TYPE("(a{oa{sa{sv}}})"),
            G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, nullptr);
        if (res) {
            GVariant* objects = g_variant_get_child_value(res, 0);
            GVariantIter iter;
            g_variant_iter_init(&iter, objects);
            const gchar* obj_path = nullptr;
            GVariant* ifaces = nullptr;
            while (g_variant_iter_next(&iter, "{&o@a{sa{sv}}}", &obj_path, &ifaces)) {
                if (dev_path == obj_path) {
                    GVariant* dp = g_variant_lookup_value(ifaces, "org.bluez.Device1", G_VARIANT_TYPE("a{sv}"));
                    if (dp) {
                        const gchar* nm = nullptr;
                        if (g_variant_lookup(dp, "Name", "&s", &nm)) dev_name = nm;
                        g_variant_unref(dp);
                    }
                }
                std::string op = obj_path;
                if (op.rfind(dev_path + "/", 0) == 0) {
                    GVariant* cp = g_variant_lookup_value(ifaces, "org.bluez.GattCharacteristic1", G_VARIANT_TYPE("a{sv}"));
                    if (cp) {
                        const gchar* uuid = nullptr;
                        if (g_variant_lookup(cp, "UUID", "&s", &uuid) && to_lower(uuid) == BLE_MIDI_CHAR_UUID) {
                            char_path = op;
                        }
                        g_variant_unref(cp);
                    }
                }
                g_variant_unref(ifaces);
            }
            g_variant_unref(objects);
            g_variant_unref(res);
        }
        if (char_path.empty()) g_usleep(200000);
    }

    if (char_path.empty()) {
        std::lock_guard<std::mutex> lock(state_mutex_);
        status_text_ = "BT: No es BLE-MIDI";
        return;
    }

    attach_characteristic(dev_path, dev_name, char_path);
}

void BleMidi::do_disconnect() {
    std::string dev;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        dev = active_dev_path_;
    }
    detach_characteristic();
    if (bus_ && !dev.empty()) {
        GVariant* r = g_dbus_connection_call_sync(
            bus_, "org.bluez", dev.c_str(), "org.bluez.Device1", "Disconnect",
            nullptr, nullptr, G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, nullptr);
        if (r) g_variant_unref(r);
    }
    refresh_devices(false);
}

void BleMidi::attach_characteristic(const std::string& dev_path, const std::string& dev_name, const std::string& char_path) {
    if (!bus_) return;
    detach_characteristic();

    sub_char_id_ = g_dbus_connection_signal_subscribe(
        bus_, "org.bluez", "org.freedesktop.DBus.Properties", "PropertiesChanged",
        char_path.c_str(), nullptr, G_DBUS_SIGNAL_FLAGS_NONE,
        &BleMidi::on_properties_changed, this, nullptr);

    sub_dev_id_ = g_dbus_connection_signal_subscribe(
        bus_, "org.bluez", "org.freedesktop.DBus.Properties", "PropertiesChanged",
        dev_path.c_str(), nullptr, G_DBUS_SIGNAL_FLAGS_NONE,
        &BleMidi::on_properties_changed, this, nullptr);

    GError* err = nullptr;
    GVariant* rn = g_dbus_connection_call_sync(
        bus_, "org.bluez", char_path.c_str(), "org.bluez.GattCharacteristic1", "StartNotify",
        nullptr, nullptr, G_DBUS_CALL_FLAGS_NONE, 5000, nullptr, &err);
    if (!rn) {
        std::fprintf(stderr, "BleMidi StartNotify error: %s\n", err ? err->message : "unknown");
        if (err) g_error_free(err);
        detach_characteristic();
        std::lock_guard<std::mutex> lock(state_mutex_);
        status_text_ = "BT: Fallo StartNotify";
        return;
    }
    g_variant_unref(rn);

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        active_dev_path_ = dev_path;
        active_char_path_ = char_path;
        status_text_ = "BT: " + dev_name;
    }
    connected_.store(true);
}

void BleMidi::detach_characteristic() {
    if (bus_) {
        if (sub_char_id_) { g_dbus_connection_signal_unsubscribe(bus_, sub_char_id_); sub_char_id_ = 0; }
        if (sub_dev_id_)  { g_dbus_connection_signal_unsubscribe(bus_, sub_dev_id_);  sub_dev_id_ = 0; }
        std::string cp;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            cp = active_char_path_;
        }
        if (!cp.empty()) {
            GVariant* r = g_dbus_connection_call_sync(
                bus_, "org.bluez", cp.c_str(), "org.bluez.GattCharacteristic1", "StopNotify",
                nullptr, nullptr, G_DBUS_CALL_FLAGS_NONE, 1000, nullptr, nullptr);
            if (r) g_variant_unref(r);
        }
    }
    connected_.store(false);
    running_status_ = 0;
    data_len_ = 0;
    expected_data_ = 0;
    in_sysex_ = false;
    std::lock_guard<std::mutex> lock(state_mutex_);
    active_dev_path_.clear();
    active_char_path_.clear();
    status_text_ = "BT: Desconectado";
}

void BleMidi::on_properties_changed(GDBusConnection*, const gchar*, const gchar* obj_path,
                                      const gchar*, const gchar*, GVariant* params, gpointer user_data) {
    auto* self = static_cast<BleMidi*>(user_data);
    const gchar* iface_name = nullptr;
    GVariant* changed = nullptr;
    g_variant_get(params, "(&s@a{sv}@as)", &iface_name, &changed, nullptr);

    if (iface_name && std::string(iface_name) == "org.bluez.GattCharacteristic1") {
        GVariant* val = g_variant_lookup_value(changed, "Value", G_VARIANT_TYPE("ay"));
        if (val) {
            gsize n = 0;
            const uint8_t* bytes = static_cast<const uint8_t*>(g_variant_get_fixed_array(val, &n, 1));
            if (bytes && n > 0) self->parse_ble_midi(bytes, n);
            g_variant_unref(val);
        }
    } else if (iface_name && std::string(iface_name) == "org.bluez.Device1") {
        gboolean conn = TRUE;
        if (g_variant_lookup(changed, "Connected", "b", &conn) && !conn) {
            std::string active;
            {
                std::lock_guard<std::mutex> lock(self->state_mutex_);
                active = self->active_dev_path_;
            }
            if (obj_path && active == obj_path) {
                self->detach_characteristic();
            }
        }
    }

    if (changed) g_variant_unref(changed);
}

void BleMidi::parse_ble_midi(const uint8_t* data, size_t len) {
    if (len < 2 || (data[0] & 0x80) == 0) return;

    bool after_msg = true;
    for (size_t i = 1; i < len; ++i) {
        uint8_t b = data[i];
        if (in_sysex_) {
            if (b == 0xF7) {
                in_sysex_ = false;
                after_msg = true;
            }
            continue;
        }
        if (b & 0x80) {
            if (after_msg) {
                after_msg = false;
                continue;
            }
            if (b >= 0xF8) {
                after_msg = true;
                continue;
            }
            if (b == 0xF0) {
                in_sysex_ = true;
                running_status_ = 0;
                expected_data_ = 0;
                data_len_ = 0;
                continue;
            }
            running_status_ = b;
            data_len_ = 0;
            uint8_t hi = b & 0xF0;
            if (hi == 0xC0 || hi == 0xD0 || b == 0xF1 || b == 0xF3) {
                expected_data_ = 1;
            } else if (hi == 0x80 || hi == 0x90 || hi == 0xA0 || hi == 0xB0 || hi == 0xE0 || b == 0xF2) {
                expected_data_ = 2;
            } else {
                expected_data_ = 0;
                after_msg = true;
            }
        } else {
            after_msg = false;
            if (running_status_ == 0 || expected_data_ == 0) continue;
            data_buf_[data_len_++] = b;
            if (data_len_ >= expected_data_) {
                dispatch_midi(running_status_, data_buf_[0], expected_data_ > 1 ? data_buf_[1] : 0);
                data_len_ = 0;
                after_msg = true;
            }
        }
    }
}

void BleMidi::dispatch_midi(uint8_t status, uint8_t d1, uint8_t d2) {
    uint8_t type = status & 0xF0;
    int ch = status & 0x0F;
    switch (type) {
        case 0x80: synth_.note_off(ch, d1); break;
        case 0x90: synth_.note_on(ch, d1, d2); break;
        case 0xB0: synth_.control_change(ch, d1, d2); break;
        case 0xE0: synth_.pitch_bend(ch, (static_cast<int>(d2) << 7) | d1); break;
        default: break;
    }
}
