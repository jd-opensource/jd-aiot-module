#include "svc_dev_info.h"
#include "app_event.h"
#include "app_mem.h"

#include <string.h>

#include "joyinside_log.h"

#include "joyinside_kv.h"
#include "joyinside_err.h"

#define DEV_INFO_STR_MAX  1024

static const char *TAG = "svc_dev_info";

esp_err_t dev_info_get(const char *key, char *buf, int len)
{
    if (!buf || len <= 0) {
        joyinside_log_err(TAG, "Get failed: buf NULL or len <= 0");
        return ESP_ERR_INVALID_ARG;
    }
    char *tmp = (char *)app_mem_alloc(len);
    if (!tmp) {
        joyinside_log_err(TAG, "Get '%s' failed: OOM for %d bytes", key, len);
        return ESP_ERR_NO_MEM;
    }
    int glen = len;
    int ret = joyinside_kv_get(key, tmp, &glen);
    if (ret == JOYINSIDE_OK) {
        memcpy(buf, tmp, glen);
        /* Only NUL-terminate when there is room: fixed-size binary values
           (int pid/vol, keys) fill the buffer exactly and must not be altered. */
        if (glen < len) {
            buf[glen] = '\0';
        }
    }
    app_mem_free(tmp);
    return (ret == JOYINSIDE_OK) ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t dev_info_set(const char *key, const void *buf, int len)
{
    if (!buf || len <= 0) {
        joyinside_log_err(TAG, "Set failed: buf NULL or len <= 0");
        return ESP_ERR_INVALID_ARG;
    }
    char *tmp = (char *)app_mem_alloc(len);
    if (!tmp) {
        joyinside_log_err(TAG, "Set '%s' failed: OOM for %d bytes", key, len);
        return ESP_ERR_NO_MEM;
    }
    memcpy(tmp, buf, len);
    int ret = joyinside_kv_set(key, tmp, len);
    app_mem_free(tmp);
    return (ret == JOYINSIDE_OK) ? ESP_OK : ESP_FAIL;
}

esp_err_t dev_info_del(const char *key)
{
    if (!key) {
        joyinside_log_err(TAG, "Del failed: key NULL");
        return ESP_ERR_INVALID_ARG;
    }
    int ret = joyinside_kv_del(key);
    return (ret == JOYINSIDE_OK) ? ESP_OK : ESP_FAIL;
}

dev_info_status_t dev_info_check(void)
{
    char *tmp = (char *)app_mem_alloc(DEV_INFO_STR_MAX);
    if (!tmp) {
        joyinside_log_err(TAG, "Check failed: OOM");
        return DEV_INFO_UNKNOWN;
    }
    dev_info_status_t status = DEV_INFO_UNKNOWN;

    if (dev_info_get(KV_JOYINSIDE_APPID, tmp, DEV_INFO_STR_MAX) != ESP_OK ||
        dev_info_get(KV_JOYINSIDE_AK_ID, tmp, DEV_INFO_STR_MAX) != ESP_OK ||
        dev_info_get(KV_JOYINSIDE_AK_SECRET, tmp, DEV_INFO_STR_MAX) != ESP_OK ||
        dev_info_get(KV_JOYINSIDE_VENDORID, tmp, DEV_INFO_STR_MAX) != ESP_OK) {
        status = DEV_INFO_NO_JOYINSIDE;
        goto done;
    }
    if (dev_info_get(KV_SSID, tmp, DEV_INFO_STR_MAX) != ESP_OK) {
        status = DEV_INFO_NO_WIFI;
        goto done;
    }
    if (dev_info_get(KV_DEV_PID, tmp, DEV_INFO_STR_MAX) != ESP_OK) {
        status = DEV_INFO_NO_XIOT_PID;
        goto done;
    }
    if (dev_info_get(KV_CONFIG_REQUEST_URL, tmp, DEV_INFO_STR_MAX) != ESP_OK) {
        status = DEV_INFO_NO_XIOT_INFO;
        goto done;
    }
    status = DEV_INFO_OK;

done:
    app_mem_free(tmp);
    return status;
}

static void on_info_check(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;
    dev_info_status_t st = dev_info_check();
    switch (st) {
        case DEV_INFO_OK:
            joyinside_log_info(TAG, "Info check: provisioned, connecting Wi-Fi");
            app_event_post(APP_EVT_WIFI_CONNECT_START);
            break;
        case DEV_INFO_NO_WIFI:
        case DEV_INFO_NO_XIOT_INFO:
            joyinside_log_info(TAG, "Info check: needs provisioning (status %d), starting BLE", (int)st);
            app_event_post(APP_EVT_BLE_START);
            break;
        case DEV_INFO_NO_JOYINSIDE:
        case DEV_INFO_NO_XIOT_PID:
            joyinside_log_warn(TAG, "Info check: waiting for UART provisioning info (status %d)", (int)st);
            break;
        default:
            joyinside_log_err(TAG, "Info check failed: unexpected status %d", (int)st);
            break;
    }
}

static esp_err_t svc_dev_info_init(void *ctx)
{
    app_event_subscribe(APP_EVT_INFO_CHECK, on_info_check, ctx);
    joyinside_log_info(TAG, "Init 'svc_dev_info': provisioning check subscribed");
    return ESP_OK;
}

static const app_service_t s_service = {
    .name = "svc_dev_info",
    .init = svc_dev_info_init,
    .start = NULL,
    .stop = NULL,
    .deinit = NULL,
    .ctx = NULL,
};

const app_service_t *svc_dev_info_service(void)
{
    return &s_service;
}
