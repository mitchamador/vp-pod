#pragma once

#include "storage.h"

namespace SettingsKeys
{
    // NVS key names are capped at 15 characters (NVS_KEY_NAME_MAX_SIZE=16
    // includes the null terminator) - esp_err_t ESP_ERR_NVS_KEY_TOO_LONG
    // on any set*() call past that, silently, unless something happens to
    // log it (storage::setBool/setInt/setString do). SuspendTimeoutSec/
    // TranslitTrackTitle below were both over this limit from before this
    // key list had a name check applied to it - neither had ever actually
    // persisted a non-default value as a result. Check new keys against
    // this before adding them.
    //
    // "seek_as_vol" (bool) is retired - esPod::SeekMode is now an int,
    // and NVS doesn't allow reusing a key under a different value type, so
    // this is a new key rather than a migration.
    constexpr const char *SeekMode = "seek_mode";
    constexpr const char *TrackPositionFix = "track_pos_fix";
    constexpr const char *ZeroVolumeFix = "zero_vol_fix";
    constexpr const char *Volume = "volume";
    constexpr const char *UsePeerName = "use_peer_name";
    constexpr const char *esPodName = "espod_name";
    constexpr const char *SuspendTimeoutSec = "suspend_timeout"; // was "suspend_timeout_s" (17 chars) - always failed to save
    constexpr const char *BtSinkName = "bt_sink_name";
    constexpr const char *ApSsid = "ap_ssid";
    constexpr const char *ApPassword = "ap_password";
    constexpr const char *BootAp = "boot_ap";
    constexpr const char *TranslitTrackTitle = "translit_title"; // was "translit_track_title" (20 chars) - always failed to save
}