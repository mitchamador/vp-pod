#pragma once

#ifndef ARDUINO
#include "esp_err.h"
#include <string>
#include <vector>

/// @brief Bonded-device list/forget for the web UI, usable *without* the
/// A2DP backend. AP/web-UI boots never start btSource (BT and WiFi are
/// mutually exclusive in practice - see main.cpp setup()), but
/// esp_bt_gap_get_bond_device_* / esp_bt_gap_remove_bond_device need a
/// running controller + Bluedroid. init() brings up exactly that and
/// nothing more: no A2DP/AVRCP, not connectable, not discoverable - the
/// radio just sits idle. bt-codecs only, same as network/webui.
namespace btbonds
{
    struct Device
    {
        std::string mac;  // "AA:BB:CC:DD:EE:FF", upper-case
        std::string name; // from the pn_* cache, empty if never resolved
    };

    /// @brief Brings up the minimal classic-BT stack. Call once, from an
    /// AP-mode boot only (never alongside NativeA2dpBluetoothSource::
    /// begin(), which does its own init). Returns false (logged) on any
    /// failure - callers must treat the device list as unavailable then,
    /// not abort.
    bool init();

    bool isReady();

    /// @brief Current bond table, names filled from the pn_* cache. The
    /// bond table is the source of truth; the cache only adds names.
    /// False if the stack isn't up.
    bool list(std::vector<Device> &out);

    /// @brief Unpairs one device and drops its app-level traces (pn_*
    /// name cache entry, and the autoreconnect target if it's that one).
    /// ESP_OK also if it simply wasn't bonded (idempotent).
    /// ESP_ERR_INVALID_ARG: malformed MAC. ESP_ERR_INVALID_STATE: stack
    /// not up. ESP_ERR_TIMEOUT: removal requested but the device was
    /// still in the bond table after the wait.
    esp_err_t forget(const std::string &mac);
}
#endif
