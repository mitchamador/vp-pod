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
    void start();
}
#endif
