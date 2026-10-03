#pragma once

#include <string>

/// @brief MAC-suffix helper + WiFi bring-up for the web UI
/// (settings/device management/OTA).
///
/// startAccessPoint() is only ever called in AP/web-UI boot mode (see
/// main.cpp setup()), never alongside the A2DP Bluetooth connection:
/// running both at once starved Classic BT of coexistence airtime on
/// both targets (pioarduino: failed connections and eventually a
/// Bluedroid crash; bt-codecs: audio and metadata silently stop, nothing
/// logged). So WiFi and Bluetooth are mutually exclusive at the boot
/// level, same on pioarduino and bt-codecs.
namespace network
{
    /// @brief Last 3 bytes of the chip's base MAC, as 6 uppercase hex
    /// chars. The first 3 bytes are the fixed Espressif OUI - identical
    /// across every one of our own boards - so only the tail actually
    /// distinguishes two units. Shared by both the Bluetooth sink name
    /// (main.cpp's resolveBtSinkName(), needed on both targets) and the
    /// AP SSID default, so the MAC-formatting logic isn't duplicated
    /// between the two - the exact suffix value doesn't need to match
    /// between them, it's just deterministically recomputed from the
    /// same MAC each time. Available on both targets - it's just MAC
    /// formatting, nothing WiFi/coexistence-related.
    std::string macSuffix();

    /// @brief Initializes esp_netif/the default event loop (once, safe to
    /// call multiple times) and starts the ESP32 as a WiFi Access Point.
    /// AP/web-UI boot mode only - see the file comment above.
    /// @param ssid AP SSID.
    /// @param password AP password. Empty starts an open (unsecured)
    /// network; a non-empty password shorter than 8 characters is
    /// rejected in favor of an open network, since WPA2-PSK itself
    /// requires 8+ characters and would otherwise fail to apply silently.
    void startAccessPoint(const char *ssid, const char *password);
}
