#include "webui.h"

#ifndef ARDUINO
#include "webui_page.h"
#include "btbonds.h"
#include "esPod.h" // SeekMode enum + (via esPod_conf.h) the *_DEFAULT constants used below
#include "esp_http_server.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "cJSON.h"
#include <string>
#include <vector>

namespace webui
{
    static const char *TAG = "WEBUI";

    static esp_err_t indexHandler(httpd_req_t *req)
    {
        httpd_resp_set_type(req, "text/html");
        return httpd_resp_send(req, WEBUI_PAGE, HTTPD_RESP_USE_STRLEN);
    }

    // Reads a whole (small) request body into `body`. On failure it has
    // already sent the error response - the caller just returns ESP_FAIL.
    // An empty body (content_len == 0) is success with `body` empty.
    static bool readBody(httpd_req_t *req, size_t maxLen, std::string &body)
    {
        // Generous but bounded - these are short strings/numbers/bools,
        // never a file; reject anything that looks like the wrong kind
        // of request rather than trying to buffer it.
        if (req->content_len > maxLen)
        {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "body too large");
            return false;
        }

        body.assign(req->content_len, '\0');
        size_t received = 0;
        while (received < body.size())
        {
            int r = httpd_req_recv(req, &body[received], body.size() - received);
            if (r <= 0)
            {
                httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "read failed");
                return false;
            }
            received += r;
        }
        return true;
    }

    // BootAp was already reset to false at the start of this (AP-mode)
    // boot (see main.cpp setup()), so a plain restart is enough to return
    // to normal BT mode - nothing to clear here.
    static void restartTask(void *)
    {
        // Give the HTTP response below time to actually reach the phone
        // before the radio/socket disappear out from under it.
        vTaskDelay(pdMS_TO_TICKS(300));
        platform::system_restart();
    }

    static esp_err_t restartHandler(httpd_req_t *req)
    {
        httpd_resp_sendstr(req, "Restarting...");
        xTaskCreate(restartTask, "webui_restart", 2048, nullptr, 5, nullptr);
        return ESP_OK;
    }

    // Every SettingsKeys entry that's a real user-facing preference. All
    // of them, SeekMode included, only take effect on the *next* boot
    // into normal BT mode - not because each one individually lacks a
    // live setter, but because the web UI itself is only ever reachable
    // during an AP-mode boot (see main.cpp setup()), where BT/espod is
    // never started at all (_btSource stays null) - there is nothing
    // "live" to apply to. So this is a flat read/write of storage, no
    // per-field live-vs-restart distinction to track.
    //
    // Two SettingsKeys entries are deliberately left out:
    // - Volume: not a user preference - it's an internal cache the
    //   ZeroVolumeFix workaround uses to restore volume after a peer
    //   reports 0/undefined post-connect (see IBluetoothPlaybackSource::
    //   _restoreVolume/_saveVolume). Exposing it as an editable field
    //   would suggest it reflects/controls the current live volume, which
    //   it doesn't.
    // - BootAp: internal control flag, not a preference - it's always
    //   false by the time this page can even be reached (cleared at the
    //   start of the AP boot that's now serving this request), and is
    //   otherwise only ever set by the SWITCH_MODE_KEY hold or the
    //   Shuffle gesture, never meaningfully through a form.
    static esp_err_t getSettingsHandler(httpd_req_t *req)
    {
        cJSON *root = cJSON_CreateObject();

        cJSON_AddNumberToObject(root, SettingsKeys::SeekMode, storage::getInt(SettingsKeys::SeekMode, static_cast<int>(SEEK_MODE_DEFAULT)));
        cJSON_AddBoolToObject(root, SettingsKeys::TrackPositionFix, storage::getBool(SettingsKeys::TrackPositionFix, TRACK_POSITION_FIX_DEFAULT));
        cJSON_AddBoolToObject(root, SettingsKeys::ZeroVolumeFix, storage::getBool(SettingsKeys::ZeroVolumeFix, ZERO_VOLUME_FIX_DEFAULT));
        cJSON_AddBoolToObject(root, SettingsKeys::UsePeerName, storage::getBool(SettingsKeys::UsePeerName, USE_PEER_NAME_DEFAULT));
        cJSON_AddStringToObject(root, SettingsKeys::esPodName, storage::getString(SettingsKeys::esPodName, ESPIPOD_NAME).c_str());
        cJSON_AddNumberToObject(root, SettingsKeys::SuspendTimeoutSec, storage::getInt(SettingsKeys::SuspendTimeoutSec, SUSPEND_TIMEOUT_S_DEFAULT));
        cJSON_AddBoolToObject(root, SettingsKeys::TranslitTrackTitle, storage::getBool(SettingsKeys::TranslitTrackTitle, TRANSLIT_TRACK_TITLE_DEFAULT));
        cJSON_AddStringToObject(root, SettingsKeys::BtSinkName, storage::getString(SettingsKeys::BtSinkName, "").c_str());
        cJSON_AddStringToObject(root, SettingsKeys::ApSsid, storage::getString(SettingsKeys::ApSsid, "").c_str());
        cJSON_AddStringToObject(root, SettingsKeys::ApPassword, storage::getString(SettingsKeys::ApPassword, "").c_str());

        char *json = cJSON_PrintUnformatted(root);
        httpd_resp_set_type(req, "application/json");
        esp_err_t err = httpd_resp_sendstr(req, json);
        cJSON_free(json);
        cJSON_Delete(root);
        return err;
    }

    static esp_err_t postSettingsHandler(httpd_req_t *req)
    {
        std::string body;
        if (!readBody(req, 4096, body)) return ESP_FAIL;

        if (!body.empty())
        {
            cJSON *root = cJSON_ParseWithLength(body.c_str(), body.size());
            if (!root)
            {
                httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid JSON");
                return ESP_FAIL;
            }

            // Every field is optional (partial update) - present and the
            // right JSON type is the only bar to applying it. SeekMode is
            // range-checked against the enum; SuspendTimeoutSec against
            // >0; everything else is already made safe by its own
            // consumer (network::startAccessPoint() already truncates an
            // over-length SSID/password rather than overflow, for
            // instance), so no extra validation here beyond type.
            cJSON *item;

            item = cJSON_GetObjectItemCaseSensitive(root, SettingsKeys::SeekMode);
            if (cJSON_IsNumber(item) && item->valueint >= 0 && item->valueint < static_cast<int>(SeekMode::MaxMode))
                storage::setInt(SettingsKeys::SeekMode, item->valueint);

            item = cJSON_GetObjectItemCaseSensitive(root, SettingsKeys::TrackPositionFix);
            if (cJSON_IsBool(item)) storage::setBool(SettingsKeys::TrackPositionFix, cJSON_IsTrue(item));

            item = cJSON_GetObjectItemCaseSensitive(root, SettingsKeys::ZeroVolumeFix);
            if (cJSON_IsBool(item)) storage::setBool(SettingsKeys::ZeroVolumeFix, cJSON_IsTrue(item));

            item = cJSON_GetObjectItemCaseSensitive(root, SettingsKeys::UsePeerName);
            if (cJSON_IsBool(item)) storage::setBool(SettingsKeys::UsePeerName, cJSON_IsTrue(item));

            item = cJSON_GetObjectItemCaseSensitive(root, SettingsKeys::esPodName);
            if (cJSON_IsString(item) && item->valuestring[0] != '\0') storage::setString(SettingsKeys::esPodName, item->valuestring);

            item = cJSON_GetObjectItemCaseSensitive(root, SettingsKeys::SuspendTimeoutSec);
            if (cJSON_IsNumber(item) && item->valueint > 0) storage::setInt(SettingsKeys::SuspendTimeoutSec, item->valueint);

            item = cJSON_GetObjectItemCaseSensitive(root, SettingsKeys::TranslitTrackTitle);
            if (cJSON_IsBool(item)) storage::setBool(SettingsKeys::TranslitTrackTitle, cJSON_IsTrue(item));

            item = cJSON_GetObjectItemCaseSensitive(root, SettingsKeys::BtSinkName);
            if (cJSON_IsString(item) && item->valuestring[0] != '\0') storage::setString(SettingsKeys::BtSinkName, item->valuestring);

            item = cJSON_GetObjectItemCaseSensitive(root, SettingsKeys::ApSsid);
            if (cJSON_IsString(item) && item->valuestring[0] != '\0') storage::setString(SettingsKeys::ApSsid, item->valuestring);

            item = cJSON_GetObjectItemCaseSensitive(root, SettingsKeys::ApPassword);
            // Empty is a deliberate, valid value here (open network) -
            // unlike every other string field above, so no empty check.
            if (cJSON_IsString(item)) storage::setString(SettingsKeys::ApPassword, item->valuestring);

            cJSON_Delete(root);
        }

        // Echo back the settings as they now stand, same shape as GET -
        // saves the page a second round trip after a save.
        return getSettingsHandler(req);
    }

    // Same JSON shape for GET /api/devices and the POST /api/forget
    // response: [{"mac": "AA:BB:...", "name": "..."}, ...]. The bond table
    // is the source of truth (see btbonds.h); "name" is "" when the peer's
    // name was never resolved.
    static esp_err_t sendDevicesJson(httpd_req_t *req)
    {
        std::vector<btbonds::Device> devices;
        if (!btbonds::list(devices))
        {
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "bluetooth unavailable");
            return ESP_FAIL;
        }

        cJSON *arr = cJSON_CreateArray();
        for (const auto &d : devices)
        {
            cJSON *obj = cJSON_CreateObject();
            cJSON_AddStringToObject(obj, "mac", d.mac.c_str());
            cJSON_AddStringToObject(obj, "name", d.name.c_str());
            cJSON_AddItemToArray(arr, obj);
        }

        char *json = cJSON_PrintUnformatted(arr);
        cJSON_Delete(arr);
        if (!json)
        {
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "out of memory");
            return ESP_FAIL;
        }
        httpd_resp_set_type(req, "application/json");
        esp_err_t err = httpd_resp_sendstr(req, json);
        cJSON_free(json);
        return err;
    }

    static esp_err_t getDevicesHandler(httpd_req_t *req)
    {
        return sendDevicesJson(req);
    }

    // Body: {"mac": "AA:BB:CC:DD:EE:FF"}. Responds with the updated list.
    static esp_err_t postForgetHandler(httpd_req_t *req)
    {
        std::string body;
        if (!readBody(req, 256, body)) return ESP_FAIL;

        cJSON *root = cJSON_ParseWithLength(body.c_str(), body.size());
        if (!root)
        {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid JSON");
            return ESP_FAIL;
        }
        cJSON *mac = cJSON_GetObjectItemCaseSensitive(root, "mac");
        if (!cJSON_IsString(mac))
        {
            cJSON_Delete(root);
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing \"mac\"");
            return ESP_FAIL;
        }

        esp_err_t err = btbonds::forget(mac->valuestring);
        cJSON_Delete(root);

        if (err == ESP_ERR_INVALID_ARG)
        {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid MAC");
            return ESP_FAIL;
        }
        if (err != ESP_OK)
        {
            ESP_LOGW(TAG, "forget failed: %s", esp_err_to_name(err));
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "forget failed");
            return ESP_FAIL;
        }
        return sendDevicesJson(req);
    }

    void start()
    {
        httpd_config_t config = HTTPD_DEFAULT_CONFIG();
        // One phone at a time (AP max_connection=1): a small socket pool
        // is enough and saves heap next to the Bluetooth stack.
        config.max_open_sockets = 3;
        config.lru_purge_enable = true;
        // Default is 8; we're at 6 now (/, /api/restart, GET+POST
        // /api/settings, GET /api/devices, POST /api/forget) - /api/ota
        // makes 7. Bump this before adding anything past 8, or new
        // registrations will silently fail past the limit.
        config.max_uri_handlers = 8;

        httpd_handle_t server = nullptr;
        esp_err_t err = httpd_start(&server, &config);
        if (err != ESP_OK)
        {
            ESP_LOGE(TAG, "httpd_start failed: %s", esp_err_to_name(err));
            return;
        }

        httpd_uri_t index = {};
        index.uri = "/";
        index.method = HTTP_GET;
        index.handler = indexHandler;
        err = httpd_register_uri_handler(server, &index);
        if (err != ESP_OK) ESP_LOGE(TAG, "register / failed: %s", esp_err_to_name(err));

        httpd_uri_t restart = {};
        restart.uri = "/api/restart";
        restart.method = HTTP_POST;
        restart.handler = restartHandler;
        err = httpd_register_uri_handler(server, &restart);
        if (err != ESP_OK) ESP_LOGE(TAG, "register /api/restart failed: %s", esp_err_to_name(err));

        httpd_uri_t getSettings = {};
        getSettings.uri = "/api/settings";
        getSettings.method = HTTP_GET;
        getSettings.handler = getSettingsHandler;
        err = httpd_register_uri_handler(server, &getSettings);
        if (err != ESP_OK) ESP_LOGE(TAG, "register GET /api/settings failed: %s", esp_err_to_name(err));

        httpd_uri_t postSettings = {};
        postSettings.uri = "/api/settings";
        postSettings.method = HTTP_POST;
        postSettings.handler = postSettingsHandler;
        err = httpd_register_uri_handler(server, &postSettings);
        if (err != ESP_OK) ESP_LOGE(TAG, "register POST /api/settings failed: %s", esp_err_to_name(err));

        httpd_uri_t getDevices = {};
        getDevices.uri = "/api/devices";
        getDevices.method = HTTP_GET;
        getDevices.handler = getDevicesHandler;
        err = httpd_register_uri_handler(server, &getDevices);
        if (err != ESP_OK) ESP_LOGE(TAG, "register GET /api/devices failed: %s", esp_err_to_name(err));

        httpd_uri_t postForget = {};
        postForget.uri = "/api/forget";
        postForget.method = HTTP_POST;
        postForget.handler = postForgetHandler;
        err = httpd_register_uri_handler(server, &postForget);
        if (err != ESP_OK) ESP_LOGE(TAG, "register POST /api/forget failed: %s", esp_err_to_name(err));

        ESP_LOGI(TAG, "HTTP server started");
    }
}
#endif