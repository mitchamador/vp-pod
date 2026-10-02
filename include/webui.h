#pragma once

/// @brief Embedded web UI served over the WiFi AP (settings, bonded
/// devices, OTA). bt-codecs only, same as network::startAccessPoint() -
/// see network.h for why.
#ifndef ARDUINO
namespace webui
{
    /// @brief Starts esp_http_server and registers the UI's handlers.
    /// Call after network::startAccessPoint(). A failure here is logged
    /// and swallowed (no abort): the web UI is a secondary feature and
    /// must never take the iPod emulator itself down with it.
    /// @param apPassword The password the AP was *actually started with*
    /// (not whatever is in NVS right now - a password changed through this
    /// very UI only takes effect on the next AP boot). Firmware upload is
    /// enabled only if it is not one of the known defaults and is long
    /// enough to have been a real WPA2 password (otherwise
    /// startAccessPoint() ran an open network).
    void start(const char *apPassword);
}
#endif