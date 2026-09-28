#pragma once

#include <string>

/// @brief MAC-suffix helper + WiFi bring-up for the web UI
/// (settings/device management/OTA).
///
/// startAccessPoint() is bt-codecs-only (see the #ifndef ARDUINO guard
/// below) - on pioarduino, running the AP alongside the already-active
/// A2DP Bluetooth connection starved Classic BT of coexistence airtime
/// badly enough to repeatedly fail the connection and eventually crash
/// Bluedroid outright (confirmed by testing with the AP call removed
/// entirely - BT then connects cleanly). bt-codecs doesn't hit this.
/// pioarduino is a secondary/legacy target already, so rather than chase
/// coexistence tuning further, the web UI simply isn't built for it.
/// Revisit only as a deliberate separate feature (fully separate AP-only
/// vs BT-only boot paths, not both at once) if it's ever actually needed
/// there.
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

#ifndef ARDUINO
    /// @brief Initializes esp_netif/the default event loop (once, safe to
    /// call multiple times) and starts the ESP32 as a WiFi Access Point.
    /// bt-codecs only - see the file comment above.
    /// @param ssid AP SSID.
    /// @param password AP password. Empty starts an open (unsecured)
    /// network; a non-empty password shorter than 8 characters is
    /// rejected in favor of an open network, since WPA2-PSK itself
    /// requires 8+ characters and would otherwise fail to apply silently.
    void startAccessPoint(const char *ssid, const char *password);
#endif
}
