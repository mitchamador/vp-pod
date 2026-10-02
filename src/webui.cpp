#include "webui.h"

#ifndef ARDUINO
#include "webui_page.h"
#include "btbonds.h"
#include "esPod.h" // SeekMode enum + (via esPod_conf.h) the *_DEFAULT constants used below
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "cJSON.h"
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace webui
{
    static const char *TAG = "WEBUI";

    // Firmware upload is only offered when the AP password isn't a known
    // default (see start()). Add retired defaults here when
    // AP_PASSWORD_DEFAULT ever changes: the old value stays persisted in
    // NVS on existing units and would otherwise count as "custom".
    static const char *const KNOWN_DEFAULT_PASSWORDS[] = {
        AP_PASSWORD_DEFAULT,
    };

    static bool s_otaEnabled = false;
    static std::atomic<bool> s_otaBusy{false};
    static std::atomic<uint32_t> s_lastActivityMs{0};

    // Every handler calls this first: it's what the idle timeout watches.
    static void touch()
    {
        s_lastActivityMs = platform::time_now_ms();
    }

    // Error response with an arbitrary status line (httpd_resp_send_err()
    // only knows a fixed set of codes - no 403/409/413 body text).
    // Returns ESP_FAIL so a handler can `return sendError(...)`.
    static esp_err_t sendError(httpd_req_t *req, const char *status, const char *msg)
    {
        httpd_resp_set_status(req, status);
        httpd_resp_set_type(req, "text/plain");
        httpd_resp_sendstr(req, msg);
        return ESP_FAIL;
    }

    static esp_err_t indexHandler(httpd_req_t *req)
    {
        touch();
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
        touch();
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
        touch();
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
        touch();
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
        touch();
        return sendDevicesJson(req);
    }

    // Body: {"mac": "AA:BB:CC:DD:EE:FF"}. Responds with the updated list.
    static esp_err_t postForgetHandler(httpd_req_t *req)
    {
        touch();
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

    // GET /api/info - what the page needs to know before drawing the
    // firmware section: whether upload is allowed at all, and how big an
    // image may be. Also what the page pings (while visible) to keep the
    // idle timeout from firing.
    static esp_err_t getInfoHandler(httpd_req_t *req)
    {
        touch();
        cJSON *root = cJSON_CreateObject();
        cJSON_AddBoolToObject(root, "ota", s_otaEnabled);
        const esp_partition_t *next = esp_ota_get_next_update_partition(nullptr);
        cJSON_AddNumberToObject(root, "slot_size", next ? next->size : 0);
#ifdef VERSION_STRING
        cJSON_AddStringToObject(root, "version", VERSION_STRING);
#endif
        char *json = cJSON_PrintUnformatted(root);
        cJSON_Delete(root);
        if (!json) return sendError(req, "500 Internal Server Error", "out of memory");
        httpd_resp_set_type(req, "application/json");
        esp_err_t err = httpd_resp_sendstr(req, json);
        cJSON_free(json);
        return err;
    }

    // POST /api/ota - raw firmware image as the request body (no
    // multipart). Everything here is explicit error handling on purpose,
    // no ESP_ERROR_CHECK: a failed upload (dropped WiFi, bad file, flash
    // error) must leave the running firmware untouched and the device up,
    // never reboot it. Only the *success* path restarts. The running
    // slot is never written - esp_ota_get_next_update_partition() is
    // always the other one - so every failure below is recoverable by
    // simply trying again.
    static esp_err_t postOtaHandler(httpd_req_t *req)
    {
        touch();

        if (!s_otaEnabled)
            return sendError(req, "403 Forbidden", "firmware update is disabled: change the AP password first");

        bool expected = false;
        if (!s_otaBusy.compare_exchange_strong(expected, true))
            return sendError(req, "409 Conflict", "an update is already in progress");

        // Clears s_otaBusy on every exit path, including the early returns.
        struct BusyGuard
        {
            bool release = true;
            ~BusyGuard() { if (release) s_otaBusy = false; }
        } guard;

        const size_t total = req->content_len;
        if (total == 0)
            return sendError(req, "400 Bad Request", "empty body");

        const esp_partition_t *part = esp_ota_get_next_update_partition(nullptr);
        if (!part)
            return sendError(req, "500 Internal Server Error", "no OTA partition");
        if (total > part->size)
        {
            ESP_LOGW(TAG, "OTA rejected: image %u bytes > slot %u bytes", (unsigned) total, (unsigned) part->size);
            return sendError(req, "413 Payload Too Large", "image does not fit into the OTA slot");
        }

        ESP_LOGI(TAG, "OTA start: %u bytes -> %s @0x%x (free heap %u)", (unsigned) total, part->label,
                 (unsigned) part->address, (unsigned) esp_get_free_heap_size());

        esp_ota_handle_t handle = 0;
        // Sequential-writes mode erases sectors as they're written instead
        // of the whole image range up front - no multi-second stall before
        // the first byte is accepted (which would also stall the upload
        // progress). Fine because we only ever write front to back.
        esp_err_t err = esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &handle);
        if (err != ESP_OK)
        {
            ESP_LOGE(TAG, "esp_ota_begin failed: %s", esp_err_to_name(err));
            return sendError(req, "500 Internal Server Error", "could not start the update");
        }

        constexpr size_t CHUNK = 4096;
        char *buf = static_cast<char *>(malloc(CHUNK));
        if (!buf)
        {
            esp_ota_abort(handle);
            return sendError(req, "500 Internal Server Error", "out of memory");
        }

        size_t remaining = total;
        int timeouts = 0;
        const char *failure = nullptr; // set => abort with this message
        while (remaining > 0)
        {
            int r = httpd_req_recv(req, buf, remaining < CHUNK ? remaining : CHUNK);
            if (r == HTTPD_SOCK_ERR_TIMEOUT)
            {
                // A stalled phone/WiFi hiccup, not (yet) a failure - but
                // not forever either (~5s per attempt).
                if (++timeouts > 6) { failure = "upload timed out"; break; }
                continue;
            }
            if (r <= 0) { failure = "connection lost during upload"; break; }
            timeouts = 0;

            err = esp_ota_write(handle, buf, r);
            if (err != ESP_OK)
            {
                ESP_LOGE(TAG, "esp_ota_write failed: %s", esp_err_to_name(err));
                failure = "flash write failed";
                break;
            }
            remaining -= r;
        }
        free(buf);

        if (failure)
        {
            esp_ota_abort(handle);
            ESP_LOGW(TAG, "OTA aborted at %u/%u bytes: %s", (unsigned) (total - remaining), (unsigned) total, failure);
            // The socket may already be gone; the send is best-effort.
            return sendError(req, "500 Internal Server Error", failure);
        }

        // Validates the image (header, checksum, SHA-256). The handle is
        // consumed either way - no esp_ota_abort() after this.
        err = esp_ota_end(handle);
        if (err != ESP_OK)
        {
            ESP_LOGE(TAG, "esp_ota_end failed: %s", esp_err_to_name(err));
            if (err == ESP_ERR_OTA_VALIDATE_FAILED)
                return sendError(req, "400 Bad Request", "not a valid firmware image");
            return sendError(req, "500 Internal Server Error", "image validation failed");
        }

        // Refuse an image built for another firmware/framework (the
        // pioarduino env builds under a different project name): it would
        // boot as "pending verify" here and never confirm itself, so the
        // bootloader would roll it back on the next reset.
        esp_app_desc_t newDesc, curDesc;
        if (esp_ota_get_partition_description(part, &newDesc) != ESP_OK ||
            esp_ota_get_partition_description(esp_ota_get_running_partition(), &curDesc) != ESP_OK)
        {
            return sendError(req, "400 Bad Request", "could not read the image description");
        }
        if (strncmp(newDesc.project_name, curDesc.project_name, sizeof(newDesc.project_name)) != 0)
        {
            ESP_LOGW(TAG, "OTA rejected: project '%.32s' != running '%.32s'", newDesc.project_name, curDesc.project_name);
            return sendError(req, "400 Bad Request", "image belongs to a different firmware");
        }

        err = esp_ota_set_boot_partition(part);
        if (err != ESP_OK)
        {
            ESP_LOGE(TAG, "esp_ota_set_boot_partition failed: %s", esp_err_to_name(err));
            return sendError(req, "500 Internal Server Error", "could not select the new image");
        }

        ESP_LOGI(TAG, "OTA done (%.32s %.32s) - restarting", newDesc.project_name, newDesc.version);
        httpd_resp_sendstr(req, "OK");
        // Stays "busy" from here on - nothing else should start a second
        // upload in the 300 ms before the restart.
        guard.release = false;
        xTaskCreate(restartTask, "webui_restart", 2048, nullptr, 5, nullptr);
        return ESP_OK;
    }

    // Leaves AP mode by itself after AP_IDLE_TIMEOUT_S without any HTTP
    // request (see esPod_conf.h). BootAp is already false (cleared at the
    // start of this boot), so a plain restart lands in normal BT mode.
    static void idleTask(void *)
    {
        const uint32_t timeoutMs = static_cast<uint32_t>(AP_IDLE_TIMEOUT_S) * 1000u;
        while (true)
        {
            vTaskDelay(pdMS_TO_TICKS(5000));
            if (s_otaBusy) { touch(); continue; }
            if (platform::time_now_ms() - s_lastActivityMs > timeoutMs)
            {
                ESP_LOGI(TAG, "no web UI activity for %d s - back to normal mode", (int) AP_IDLE_TIMEOUT_S);
                platform::system_restart();
            }
        }
    }

    void start(const char *apPassword)
    {
        // Upload only when the AP is actually protected by something that
        // isn't published in the repository: >=8 chars (shorter/empty runs
        // an open network, see network::startAccessPoint()) and not a
        // known default.
        s_otaEnabled = strlen(apPassword) >= 8;
        for (const char *def : KNOWN_DEFAULT_PASSWORDS)
            if (strcmp(apPassword, def) == 0) s_otaEnabled = false;
        ESP_LOGI(TAG, "firmware upload %s", s_otaEnabled ? "enabled" : "disabled (AP password is default, open or too short)");
        touch();

        httpd_config_t config = HTTPD_DEFAULT_CONFIG();
        // One phone at a time (AP max_connection=1): a small socket pool
        // is enough and saves heap next to the Bluetooth stack.
        config.max_open_sockets = 3;
        config.lru_purge_enable = true;
        // Default is 8; we're at 8 now (/, /api/restart, GET+POST
        // /api/settings, GET /api/devices, POST /api/forget, GET
        // /api/info, POST /api/ota) - 10 leaves a little room. Bump this
        // before registering more, or new registrations will silently
        // fail past the limit.
        config.max_uri_handlers = 10;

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

        httpd_uri_t getInfo = {};
        getInfo.uri = "/api/info";
        getInfo.method = HTTP_GET;
        getInfo.handler = getInfoHandler;
        err = httpd_register_uri_handler(server, &getInfo);
        if (err != ESP_OK) ESP_LOGE(TAG, "register GET /api/info failed: %s", esp_err_to_name(err));

        httpd_uri_t postOta = {};
        postOta.uri = "/api/ota";
        postOta.method = HTTP_POST;
        postOta.handler = postOtaHandler;
        err = httpd_register_uri_handler(server, &postOta);
        if (err != ESP_OK) ESP_LOGE(TAG, "register POST /api/ota failed: %s", esp_err_to_name(err));

        if (AP_IDLE_TIMEOUT_S > 0)
            xTaskCreate(idleTask, "webui_idle", 2048, nullptr, 3, nullptr);

        ESP_LOGI(TAG, "HTTP server started");
    }
}
#endif