#include "network.h"
#include "esp_mac.h"
#include <cstdio>

#ifndef ARDUINO
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_coexist.h"
#include "esp_log.h"
#include <cstring>
#endif

namespace network
{
    std::string macSuffix()
    {
        uint8_t mac[6] = {0};
        esp_efuse_mac_get_default(mac);
        char suffix[7];
        snprintf(suffix, sizeof(suffix), "%02X%02X%02X", mac[3], mac[4], mac[5]);
        return std::string(suffix);
    }

#ifndef ARDUINO
    void startAccessPoint(const char *ssid, const char *password)
    {
        // esp_netif_init()/esp_event_loop_create_default() are one-shot -
        // ESP_ERR_INVALID_STATE on a second call is expected if something
        // else in the app (there isn't, today) already brought up the
        // default event loop, so tolerate it rather than ESP_ERROR_CHECK
        // aborting on it.
        esp_err_t err = esp_netif_init();
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) ESP_ERROR_CHECK(err);

        err = esp_event_loop_create_default();
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) ESP_ERROR_CHECK(err);

        esp_netif_create_default_wifi_ap();

        wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
        ESP_ERROR_CHECK(esp_wifi_init(&init_cfg));

        wifi_config_t wifi_config = {};

        size_t ssid_len = strlen(ssid);
        if (ssid_len > sizeof(wifi_config.ap.ssid)) ssid_len = sizeof(wifi_config.ap.ssid);
        memcpy(wifi_config.ap.ssid, ssid, ssid_len);
        wifi_config.ap.ssid_len = ssid_len;
        wifi_config.ap.channel = 1;
        // Only ever one phone connects to configure settings/flash OTA -
        // trims the per-slot STA structures the driver reserves at softAP
        // start, right where the heap allocation has been failing.
        wifi_config.ap.max_connection = 1;
        wifi_config.ap.authmode = WIFI_AUTH_WPA2_PSK;
        wifi_config.ap.pmf_cfg.required = false;

        size_t pass_len = strlen(password);
        if (pass_len == 0)
        {
            wifi_config.ap.authmode = WIFI_AUTH_OPEN;
        }
        else if (pass_len < 8)
        {
            // WPA2-PSK's own minimum - esp_wifi_set_config would otherwise
            // fail outright on a too-short password, taking the whole AP
            // down with it. Fall back to open rather than that.
            ESP_LOGW("NET", "AP password too short (%d chars, need 8+) - starting open network instead", (int) pass_len);
            wifi_config.ap.authmode = WIFI_AUTH_OPEN;
        }
        else
        {
            if (pass_len >= sizeof(wifi_config.ap.password)) pass_len = sizeof(wifi_config.ap.password) - 1;
            memcpy(wifi_config.ap.password, password, pass_len);
        }

        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wifi_config));
        ESP_ERROR_CHECK(esp_wifi_start());

        // Coexistence tuning (see NET log tag history) reduced but never
        // eliminated Classic BT starving under the AP's beacon timer on
        // pioarduino - which is exactly why this whole function is
        // bt-codecs-only now (see network.h). Kept here anyway: it's a
        // legitimate, harmless bias on a target that doesn't actually
        // need it to survive, and cheap insurance if bt-codecs is ever
        // pushed harder (more simultaneous BT load) in the future.
        esp_err_t coex_err = esp_coex_preference_set(ESP_COEX_PREFER_BT);
        if (coex_err != ESP_OK) ESP_LOGW("NET", "esp_coex_preference_set(BT) failed: %d", coex_err);

        ESP_LOGI("NET", "AP started: SSID=%s auth=%s", ssid,
                 wifi_config.ap.authmode == WIFI_AUTH_OPEN ? "open" : "WPA2-PSK");
    }
#endif
}
