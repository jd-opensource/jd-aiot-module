#include "svc_ble.h"

#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <sys/time.h>

#include "joyinside_log.h"
#include "esp_mac.h"
#include "esp_timer.h"

#include "app_event.h"
#include "nimble_app.h"
#include "svc_dev_info.h"
#include "drv_us673.h"

static const char *TAG = "svc_ble";

#define BLE_DEFAULT_CONFIG_URL \
    "https://api.m.jd.com/api?functionId=V1_xiot_getPublicConfig&appid=jdsmart-device-iot"

#define BLE_DID_MAX       64
#define BLE_DEV_NAME_MAX  32

/* Provisioning watchdog: if no App hands credentials over the GATT-TLS link
   within 30 minutes, stop advertising (radio + coexistence budget) and tell the
   user it failed. 1:1 with legacy conf_timer (temp_code main.c:514-518,
   CONFIG_TIMEOUT_SEC = 30*60, ble_config_timeout main.c:484-493). The timer is
   one-shot and module-private; it is stopped on success (on_ble_config) and on
   explicit stop (on_ble_stop), so it only fires when provisioning truly stalls. */
#define BLE_CONFIG_TIMEOUT_MS  (30U * 60U * 1000U)

static esp_timer_handle_t s_config_timer;   /* one-shot; module-private, created in init */

static void on_ble_config(void *usr_data, const char *server_url, const char *cert_token,
                          const char *ssid, const char *psk, const char *timestamp, void *raw_param)
{
    (void)usr_data;
    (void)raw_param;

    /* This callback runs on the NimBLE host task (see nimble_gatt_tls.c _app_cb),
       nested under the GATT-write + TLS-decrypt chain — a deep, *cumulative*
       stack (CONFIG_BT_NIMBLE_HOST_TASK_STACK_SIZE=8192), not the app_event
       dispatch task. Work here is bounded (3 small NVS writes + a non-blocking
       prompt enqueue) and the GATT ACK is already sent before we run, so the
       brief NVS stall is harmless to the link. On-target action item: if
       uxTaskGetStackHighWaterMark on the host task shows <1KB headroom after a
       provisioning round, move the persistence below onto a transient app_task
       (mirror svc_ai_cloud's connect_task) to shed both stack and blocking. */
    if (ssid == NULL) {
        joyinside_log_err(TAG, "Config: received null SSID, ignoring");
        return;
    }

    /* Persist Wi-Fi credentials first (the payload that matters); the config
       URL is written last because it is idempotent and a residual value is
       harmless (overwritten next round), so its failure need not roll back. */
    if (dev_info_set(KV_SSID, ssid, (int)strlen(ssid) + 1) != ESP_OK) {
        joyinside_log_err(TAG, "Config: save ssid failed");
        return;
    }

    const char *pw = (psk != NULL) ? psk : "";
    if (dev_info_set(KV_PSK, pw, (int)strlen(pw) + 1) != ESP_OK) {
        joyinside_log_err(TAG, "Config: save psk failed, rolling back ssid");
        (void)dev_info_del(KV_SSID);
        return;
    }

    const char *url = (server_url != NULL) ? server_url : BLE_DEFAULT_CONFIG_URL;
    if (dev_info_set(KV_CONFIG_REQUEST_URL, url, (int)strlen(url) + 1) != ESP_OK) {
        joyinside_log_warn(TAG, "Config: save config url failed (non-fatal, idempotent)");
    }

    /* Persist the one-shot cert_token (JD cloud hands it over the GATT-TLS link
       during provisioning). xiot cert activation consumes it once and then
       deletes it; best-effort here — a failure only defers activation, the
       Wi-Fi creds already landed, so no rollback. */
    if (cert_token != NULL) {
        if (dev_info_set(KV_CERT_TOKEN, cert_token, (int)strlen(cert_token) + 1) != ESP_OK) {
            joyinside_log_warn(TAG, "Config: save cert_token failed (non-fatal, activation deferred)");
        }
    }

    if (timestamp != NULL) {
        if (timestamp[0] < '0' || timestamp[0] > '9') {
            joyinside_log_warn(TAG, "Config: invalid timestamp '%s'", timestamp);
        } else {
            uint64_t ms = strtoull(timestamp, NULL, 10);
            struct timeval tv = {
                .tv_sec = (time_t)(ms / 1000U),
                .tv_usec = (suseconds_t)((ms % 1000U) * 1000U),
            };
            if (settimeofday(&tv, NULL) != 0) {
                joyinside_log_warn(TAG, "Config: settimeofday failed");
            }
        }
    }

    joyinside_log_info(TAG, "Config received for ssid '%s'; re-checking provisioning", ssid);
    (void)drv_us673_play_prompt("config_connecting.mp3");

    /* Credentials landed — disarm the provisioning watchdog before stopping
       advertising (mirrors legacy ble_config_cb's timer_free, ble.c:93). */
    if (s_config_timer != NULL) {
        esp_timer_stop(s_config_timer);
    }

    /* Stop advertising before Wi-Fi association to avoid BLE/Wi-Fi coexistence
       contention, then re-run the provisioning check (Wi-Fi creds now exist). */
    app_event_post(APP_EVT_BLE_STOP);
    app_event_post(APP_EVT_INFO_CHECK);
}

static void on_ble_start(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;

    uint8_t mac[6] = {0};
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK) {
        joyinside_log_err(TAG, "Start: read MAC failed");
        return;
    }

    char did_buf[BLE_DID_MAX] = {0};
    const char *did = NULL;   /* NULL when unprovisioned -> service-data flag 0x02, matching legacy global_get_did() */
    uint32_t pid = 0;
    uint16_t model_id = 0;

    if (dev_info_get(KV_DEV_DID, did_buf, sizeof(did_buf)) == ESP_OK && did_buf[0] != '\0') {
        did = did_buf;
    } else {
        joyinside_log_warn(TAG, "Start: no stored DID, advertising as unprovisioned");
    }
    /* PID and model_id are persisted as raw binary by the AT write-PID handler
       (dev_info_set(&pid)/(&model_id)); they must be read back the same way and
       match the legacy ble_start path. Parsing them as decimal strings (strtoul)
       yields garbage, so the JD app cannot match the product from the advertised
       service data and the device never appears in its scan list. */
    if (dev_info_get(KV_DEV_PID, (char *)&pid, sizeof(pid)) != ESP_OK) {
        joyinside_log_warn(TAG, "Start: no stored PID");
    }
    if (dev_info_get(KV_DEV_MODEL_ID, (char *)&model_id, sizeof(model_id)) != ESP_OK) {
        joyinside_log_warn(TAG, "Start: no stored model_id");
    }

    char dev_name[BLE_DEV_NAME_MAX];
    snprintf(dev_name, sizeof(dev_name), "JD.IoT.%02x%02x%02x%02x%02x%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    joyinside_log_info(TAG, "Start BLE provisioning as '%s' (pid=%lu model=%u did='%s')",
             dev_name, (unsigned long)pid, (unsigned)model_id, did ? did : "(none)");

    /* 1:1 with legacy ble_config_start: prompt "please connect" before bringing
       up the advertising, so the user hears the device is ready for pairing. */
    (void)drv_us673_play_prompt("please_connect.mp3");

    nimble_app_set_cb(on_ble_config, NULL, 0);
    nimble_app_start(dev_name, did, mac, pid, model_id);

    /* Arm the provisioning watchdog now that advertising is up — if no App
       connects within BLE_CONFIG_TIMEOUT_MS, the callback stops the radio and
       plays the failure prompt (mirrors legacy conf_timer, main.c:515). */
    if (s_config_timer != NULL) {
        esp_err_t tret = esp_timer_start_once(s_config_timer, BLE_CONFIG_TIMEOUT_MS * 1000ULL);
        if (tret != ESP_OK) {
            joyinside_log_warn(TAG, "Start: config timeout timer arm failed: %s", esp_err_to_name(tret));
        }
    }
}

static void on_ble_stop(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;

    joyinside_log_info(TAG, "Stop BLE provisioning");
    /* Defensive: disarm the watchdog whenever advertising is torn down, so a
       late timeout cannot fire after a successful stop. esp_timer_stop is a
       no-op if the timer is not running. */
    if (s_config_timer != NULL) {
        esp_timer_stop(s_config_timer);
    }
    nimble_app_stop();
}

/* Provisioning watchdog expiry. Runs on the shared esp_timer task; keep it
   non-blocking (no NimBLE/NVS calls here) — just dispatch via the event bus
   and enqueue a prompt, same channels the success path uses. The actual
   advertising teardown happens in on_ble_stop on the app_event dispatch task. */
static void on_config_timeout(void *arg)
{
    (void)arg;
    joyinside_log_warn(TAG, "Provisioning timed out after %u min; stopping BLE",
                       (unsigned)(BLE_CONFIG_TIMEOUT_MS / 60000U));
    (void)drv_us673_play_prompt("wifi_connect_failed.mp3");
    app_event_post(APP_EVT_BLE_STOP);
}

static esp_err_t svc_ble_init(void *ctx)
{
    esp_err_t ret = app_event_subscribe(APP_EVT_BLE_START, on_ble_start, ctx);
    if (ret != ESP_OK) {
        joyinside_log_err(TAG, "Init failed: subscribe BLE_START error %s", esp_err_to_name(ret));
        return ret;
    }
    ret = app_event_subscribe(APP_EVT_BLE_STOP, on_ble_stop, ctx);
    if (ret != ESP_OK) {
        joyinside_log_err(TAG, "Init failed: subscribe BLE_STOP error %s", esp_err_to_name(ret));
        return ret;
    }

    /* Create (but do not arm) the provisioning watchdog. It is armed per-round
       in on_ble_start and disarmed on success/stop. Created once here; svc_ble
       has no deinit, so it lives for the session. */
    const esp_timer_create_args_t timer_args = {
        .callback        = on_config_timeout,
        .arg             = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name            = "ble_conf_to",
    };
    ret = esp_timer_create(&timer_args, &s_config_timer);
    if (ret != ESP_OK) {
        joyinside_log_err(TAG, "Init failed: create config timeout timer: %s", esp_err_to_name(ret));
        return ret;
    }

    joyinside_log_info(TAG, "Init 'svc_ble': provisioning ready (timeout %u min)",
                       (unsigned)(BLE_CONFIG_TIMEOUT_MS / 60000U));
    return ESP_OK;
}

static const app_service_t s_service = {
    .name = "svc_ble",
    .init = svc_ble_init,
    .start = NULL,
    .stop = NULL,
    .deinit = NULL,
    .ctx = NULL,
};

const app_service_t *svc_ble_service(void)
{
    return &s_service;
}
