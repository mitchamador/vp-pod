#pragma once

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "esp_log.h"
#include "esp_bt_defs.h"
#include "esp_gap_bt_api.h"
#include "nvs_flash.h"
#include "nvs.h"

/// @brief Persistent "peer name" cache, keyed by MAC, for the web UI's
/// paired-devices list. One implementation shared by every user of it
/// (the BT backends write and sweep it, btbonds reads and erases it), on
/// both targets - it's pure NVS + classic-BT GAP calls and touches no
/// backend state. The classic-BT bond table (esp_bt_gap_get_bond_device_*)
/// is the single source of truth; this is only ever a cache on top of it.
namespace peer_names
{
    static const char *const NVS_NAMESPACE = "a2dp";

    /// "pn_" + 12 hex chars = 15 chars, right at the NVS key length limit.
    inline void keyFor(const esp_bd_addr_t bda, char out[16])
    {
        snprintf(out, 16, "pn_%02x%02x%02x%02x%02x%02x",
                 bda[0], bda[1], bda[2], bda[3], bda[4], bda[5]);
    }

    /// Upserts the name for this MAC. Empty/null names are ignored.
    inline void remember(const esp_bd_addr_t bda, const char *name)
    {
        if (!name || !name[0]) return;
        char key[16];
        keyFor(bda, key);
        nvs_handle_t handle;
        if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) return;
        esp_err_t err = nvs_set_str(handle, key, name);
        if (err == ESP_OK) err = nvs_commit(handle);
        if (err != ESP_OK) ESP_LOGW("PEERNAMES", "failed to cache peer name for %s: %s", key, esp_err_to_name(err));
        nvs_close(handle);
    }

    /// False if there's no cached name (never resolved, or erased).
    inline bool lookup(const esp_bd_addr_t bda, std::string &name)
    {
        nvs_handle_t handle;
        if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) return false;
        char key[16];
        keyFor(bda, key);
        char buf[ESP_BT_GAP_MAX_BDNAME_LEN + 1];
        size_t len = sizeof(buf);
        bool found = nvs_get_str(handle, key, buf, &len) == ESP_OK;
        nvs_close(handle);
        if (found) name = buf;
        return found;
    }

    /// Drops this MAC's entry. A missing entry is not an error.
    inline void erase(const esp_bd_addr_t bda)
    {
        nvs_handle_t handle;
        if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) return;
        char key[16];
        keyFor(bda, key);
        nvs_erase_key(handle, key);
        nvs_commit(handle);
        nvs_close(handle);
    }

    /// Drops every pn_* entry whose MAC is no longer in the classic-BT
    /// bond table - cache cleanup so names of bonds the stack itself
    /// evicted (CONFIG_BT_SMP_MAX_BONDS overflow) don't pile up forever.
    /// Called on every successful connect rather than only on an actual
    /// bond-table change (e.g. AUTH_CMPL_EVT), because neither backend
    /// exposes that event to application code without subclassing/
    /// reimplementing internals - the sweep is cheap enough (a handful of
    /// NVS reads in a small namespace) that running it slightly more often
    /// than strictly necessary costs nothing that matters.
    inline void sweepStale()
    {
        int num = esp_bt_gap_get_bond_device_num();
        // esp_bd_addr_t is a C array type (uint8_t[6]) - not Assignable,
        // so it can't live in a std::vector. A plain heap array is the
        // simplest fit for esp_bt_gap_get_bond_device_list()'s
        // esp_bd_addr_t* out-param.
        esp_bd_addr_t *bonded = nullptr;
        int actual = 0;
        if (num > 0)
        {
            bonded = new esp_bd_addr_t[num];
            actual = num;
            esp_err_t err = esp_bt_gap_get_bond_device_list(&actual, bonded);
            if (err != ESP_OK)
            {
                // Don't sweep against a list we couldn't actually fetch -
                // that would erase every cached name, not just the stale
                // ones.
                ESP_LOGW("PEERNAMES", "sweepStale: get_bond_device_list failed: %s", esp_err_to_name(err));
                delete[] bonded;
                return;
            }
        }

        nvs_iterator_t it = nullptr;
        esp_err_t find_err = nvs_entry_find(NVS_DEFAULT_PART_NAME, NVS_NAMESPACE, NVS_TYPE_STR, &it);
        std::vector<std::string> stale_keys;
        while (find_err == ESP_OK && it != nullptr)
        {
            nvs_entry_info_t info;
            nvs_entry_info(it, &info);
            if (strncmp(info.key, "pn_", 3) == 0)
            {
                bool live = false;
                for (int i = 0; i < actual; i++)
                {
                    char key[16];
                    keyFor(bonded[i], key);
                    if (strcmp(key, info.key) == 0) { live = true; break; }
                }
                if (!live) stale_keys.emplace_back(info.key);
            }
            find_err = nvs_entry_next(&it);
        }
        if (it) nvs_release_iterator(it);
        delete[] bonded;

        if (stale_keys.empty()) return;

        nvs_handle_t handle;
        if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) return;
        for (const auto &key : stale_keys)
        {
            nvs_erase_key(handle, key.c_str());
            ESP_LOGI("PEERNAMES", "sweepStale: removed stale entry %s", key.c_str());
        }
        nvs_commit(handle);
        nvs_close(handle);
    }
}
