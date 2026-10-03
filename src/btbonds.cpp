#include "btbonds.h"

#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_gap_bt_api.h"
#include "esp_log.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <cstdio>
#include <cstring>
#include <memory>

namespace btbonds
{
    static const char *TAG = "BTBONDS";

    // pn_* name cache: same namespace/keys the A2DP backends use on both
    // targets (IBluetoothPlaybackSource::_macToKey). This is another copy
    // of the key format - fold them into one helper when convenient.
    static const char *NVS_NS = "a2dp";
#ifdef ARDUINO
    // pioarduino: the "last connection" blob is owned by the ESP32-A2DP
    // library (BluetoothA2DPCommon::write_address) and lives in its own
    // namespace, unlike NativeA2DPSink's ("a2dp"). Both store the 6-byte
    // BDA under the key "last_bda".
    static const char *LAST_BDA_NS = "connected_bda";
#else
    static const char *LAST_BDA_NS = "a2dp";
#endif
    static const char *LAST_BDA_KEY = "last_bda";

    static bool s_ready = false;

    static void macToKey(const esp_bd_addr_t bda, char out[16])
    {
        // "pn_" + 12 hex chars = 15 chars, right at the NVS key length limit.
        snprintf(out, 16, "pn_%02x%02x%02x%02x%02x%02x",
                 bda[0], bda[1], bda[2], bda[3], bda[4], bda[5]);
    }

    static std::string macToString(const esp_bd_addr_t bda)
    {
        char buf[18];
        snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X",
                 bda[0], bda[1], bda[2], bda[3], bda[4], bda[5]);
        return std::string(buf);
    }

    // Strict "AA:BB:CC:DD:EE:FF" (either case) - nothing else gets near
    // esp_bt_gap_remove_bond_device().
    static bool parseMac(const std::string &s, esp_bd_addr_t out)
    {
        if (s.size() != 17) return false;
        unsigned v[6];
        int consumed = 0;
        if (sscanf(s.c_str(), "%2x:%2x:%2x:%2x:%2x:%2x%n",
                   &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &consumed) != 6 ||
            consumed != 17)
            return false;
        for (int i = 0; i < 6; i++) out[i] = static_cast<uint8_t>(v[i]);
        return true;
    }

    // Snapshot of the bond table. false on API failure (distinct from an
    // empty table, which is true with count == 0).
    static bool getBonds(std::unique_ptr<esp_bd_addr_t[]> &bonds, int &count)
    {
        count = 0;
        int num = esp_bt_gap_get_bond_device_num();
        if (num < 0)
        {
            ESP_LOGW(TAG, "get_bond_device_num failed: %d", num);
            return false;
        }
        if (num == 0) return true;

        bonds.reset(new esp_bd_addr_t[num]);
        int actual = num;
        esp_err_t err = esp_bt_gap_get_bond_device_list(&actual, bonds.get());
        if (err != ESP_OK)
        {
            ESP_LOGW(TAG, "get_bond_device_list failed: %s", esp_err_to_name(err));
            return false;
        }
        count = actual;
        return true;
    }

    static bool isBonded(const esp_bd_addr_t bda)
    {
        std::unique_ptr<esp_bd_addr_t[]> bonds;
        int count = 0;
        if (!getBonds(bonds, count)) return false;
        for (int i = 0; i < count; i++)
            if (memcmp(bonds[i], bda, ESP_BD_ADDR_LEN) == 0) return true;
        return false;
    }

    bool init()
    {
        if (s_ready) return true;

        // Same sequence as NativeA2dpBluetoothSource::begin(), minus
        // everything A2DP. mem_release(BLE) is one-way until reboot, which
        // is fine: an AP boot ends in a restart, and normal mode's own
        // begin() does the same call.
        esp_bt_controller_mem_release(ESP_BT_MODE_BLE);
        esp_bt_controller_config_t bt_cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
        bt_cfg.mode = ESP_BT_MODE_CLASSIC_BT;

        esp_err_t err = esp_bt_controller_init(&bt_cfg);
        if (err != ESP_OK)
        {
            ESP_LOGE(TAG, "esp_bt_controller_init failed: %s", esp_err_to_name(err));
            return false;
        }
        err = esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT);
        if (err != ESP_OK)
        {
            ESP_LOGE(TAG, "esp_bt_controller_enable failed: %s", esp_err_to_name(err));
            return false;
        }
        err = esp_bluedroid_init();
        if (err != ESP_OK)
        {
            ESP_LOGE(TAG, "esp_bluedroid_init failed: %s", esp_err_to_name(err));
            return false;
        }
        err = esp_bluedroid_enable();
        if (err != ESP_OK)
        {
            ESP_LOGE(TAG, "esp_bluedroid_enable failed: %s", esp_err_to_name(err));
            return false;
        }

        // Explicitly idle: nobody should be able to page or find us while
        // the radio is sharing airtime with the WiFi AP. A failure here
        // isn't fatal to listing/forgetting, only worth a warning.
        err = esp_bt_gap_set_scan_mode(ESP_BT_NON_CONNECTABLE, ESP_BT_NON_DISCOVERABLE);
        if (err != ESP_OK) ESP_LOGW(TAG, "set_scan_mode(non-connectable) failed: %s", esp_err_to_name(err));

        s_ready = true;
        ESP_LOGI(TAG, "minimal BT stack up (idle, no A2DP)");
        return true;
    }

    bool isReady()
    {
        return s_ready;
    }

    bool list(std::vector<Device> &out)
    {
        out.clear();
        if (!s_ready) return false;

        std::unique_ptr<esp_bd_addr_t[]> bonds;
        int count = 0;
        if (!getBonds(bonds, count)) return false;

        // Namespace may not exist yet (nothing ever cached) - that just
        // means no names, not an error.
        nvs_handle_t handle;
        bool have_ns = nvs_open(NVS_NS, NVS_READONLY, &handle) == ESP_OK;

        for (int i = 0; i < count; i++)
        {
            Device d;
            d.mac = macToString(bonds[i]);
            if (have_ns)
            {
                char key[16];
                macToKey(bonds[i], key);
                char name[ESP_BT_GAP_MAX_BDNAME_LEN + 1];
                size_t len = sizeof(name);
                if (nvs_get_str(handle, key, name, &len) == ESP_OK) d.name = name;
            }
            out.push_back(std::move(d));
        }
        if (have_ns) nvs_close(handle);
        return true;
    }

    esp_err_t forget(const std::string &mac)
    {
        esp_bd_addr_t bda;
        if (!parseMac(mac, bda)) return ESP_ERR_INVALID_ARG;
        if (!s_ready) return ESP_ERR_INVALID_STATE;

        esp_err_t result = ESP_OK;

        if (isBonded(bda))
        {
            esp_err_t err = esp_bt_gap_remove_bond_device(bda);
            ESP_LOGI(TAG, "remove_bond_device(%s): %s", macToString(bda).c_str(), esp_err_to_name(err));
            if (err != ESP_OK) return err;

            // The request is handled asynchronously on the BT stack's own
            // tasks - the bond table still lists the device right after
            // this returns. Wait (bounded) until it's actually gone so the
            // list we send back to the page is already correct.
            for (int i = 0; i < 40 && isBonded(bda); i++) vTaskDelay(pdMS_TO_TICKS(50));
            if (isBonded(bda))
            {
                ESP_LOGW(TAG, "%s still bonded after wait", macToString(bda).c_str());
                result = ESP_ERR_TIMEOUT;
            }
        }

        // App-level state, cleaned up whether or not the bond was still
        // there - this also clears a stale pn_* entry the sweep hadn't
        // caught yet.
        nvs_handle_t handle;
        if (nvs_open(NVS_NS, NVS_READWRITE, &handle) == ESP_OK)
        {
            char key[16];
            macToKey(bda, key);
            nvs_erase_key(handle, key); // ESP_ERR_NVS_NOT_FOUND is fine
            nvs_commit(handle);
            nvs_close(handle);
        }

        // Mirrors clean_last_connection() of both backends: without
        // dropping last_bda a forgotten device would still be the
        // autoreconnect target on the next normal-mode boot.
        if (nvs_open(LAST_BDA_NS, NVS_READWRITE, &handle) == ESP_OK)
        {
            uint8_t last[ESP_BD_ADDR_LEN];
            size_t len = sizeof(last);
            if (nvs_get_blob(handle, LAST_BDA_KEY, last, &len) == ESP_OK &&
                len == sizeof(last) && memcmp(last, bda, sizeof(last)) == 0)
            {
                nvs_erase_key(handle, LAST_BDA_KEY);
                nvs_commit(handle);
            }
            nvs_close(handle);
        }
        return result;
    }
}
