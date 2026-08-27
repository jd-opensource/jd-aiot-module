#include "svc_dev_info.h"
#include "app_event.h"
#include "app_mem.h"

#include <string.h>

#include "joyinside_log.h"

#include "joyinside_kv.h"

#define DEV_INFO_STR_MAX  1024

static const char *TAG = "svc_dev_info";

/* 内置默认产品身份灌入开关。
   默认 0:身份一律由外部 MCU 经 WRITE_PID(0x0201)烧录,空片只等待 UART;
   输出 demo / 无 MCU 板卡时置 1:开机自动灌入下方默认身份进入配网/连云流程。 */
#define DEV_INFO_SEED_DEFAULTS  0

/* 无外部 MCU 烧录时的默认产品身份(来自工厂 WRITE_PID 命令 0x0201)。 */
#define DEFAULT_DEV_PID          14776067
#define DEFAULT_ACCESSKEY_ID     "bfffdef5c2ea4f05aa175cfd"
#define DEFAULT_ACCESSKEY_SECRET "a509b775092643eab6a4fb7a791214a7"
#define DEFAULT_APPID            "11669"
#define DEFAULT_VENDORID          "100294"
#define DEFAULT_FEATURE_VERSION   1
#define DEFAULT_MODEL_ID          0

esp_err_t dev_info_get(const char *key, char *buf, int len)
{
    /* 通过临时缓冲读取键值，避免失败时污染调用方缓冲区。 */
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
    if (ret == ESP_OK) {
        memcpy(buf, tmp, glen);
        /* 仅在有剩余空间时补结束符，避免改写定长二进制值。 */
        if (glen < len) {
            buf[glen] = '\0';
        }
    }
    app_mem_free(tmp);
    return (ret == ESP_OK) ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t dev_info_set(const char *key, const void *buf, int len)
{
    /* 复制调用方数据后写入持久化键值。 */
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
    return (ret == ESP_OK) ? ESP_OK : ESP_FAIL;
}

esp_err_t dev_info_del(const char *key)
{
    /* 校验键名后删除持久化数据。 */
    if (!key) {
        joyinside_log_err(TAG, "Del failed: key NULL");
        return ESP_ERR_INVALID_ARG;
    }
    int ret = joyinside_kv_del(key);
    return (ret == ESP_OK) ? ESP_OK : ESP_FAIL;
}

dev_info_status_t dev_info_check(void)
{
    /* 按身份、网络和控制云配置顺序检查设备资料完整性。 */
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

esp_err_t dev_info_ensure_defaults(void)
{
    /* 产品身份缺失时按完整顺序写入内置默认值。 */
    /* pid 已存在则不覆盖。 */
    int pid = 0;
    if (dev_info_get(KV_DEV_PID, (char *)&pid, sizeof(pid)) == ESP_OK) {
        return ESP_OK;
    }

    pid = DEFAULT_DEV_PID;
    uint8_t feature_ver = DEFAULT_FEATURE_VERSION;
    uint16_t model_id = DEFAULT_MODEL_ID;

    joyinside_log_info(TAG, "No product info; seeding built-in defaults");

    /* 其余键先落盘,pid 最后写:任一键失败时 pid 尚未写入,
       下次调用仍会整体重灌,避免"pid 在而其余键缺失"的半配置状态。 */
    if (dev_info_set(KV_JOYINSIDE_APPID, DEFAULT_APPID, (int)strlen(DEFAULT_APPID)) != ESP_OK ||
        dev_info_set(KV_JOYINSIDE_AK_ID, DEFAULT_ACCESSKEY_ID, (int)strlen(DEFAULT_ACCESSKEY_ID)) != ESP_OK ||
        dev_info_set(KV_JOYINSIDE_AK_SECRET, DEFAULT_ACCESSKEY_SECRET, (int)strlen(DEFAULT_ACCESSKEY_SECRET)) != ESP_OK ||
        dev_info_set(KV_JOYINSIDE_VENDORID, DEFAULT_VENDORID, (int)strlen(DEFAULT_VENDORID)) != ESP_OK ||
        dev_info_set(KV_DEV_FEATURE_VERSION, &feature_ver, sizeof(feature_ver)) != ESP_OK ||
        dev_info_set(KV_DEV_MODEL_ID, &model_id, sizeof(model_id)) != ESP_OK ||
        dev_info_set(KV_DEV_PID, &pid, sizeof(pid)) != ESP_OK) {
        joyinside_log_err(TAG, "Seeding default product info failed");
        return ESP_FAIL;
    }
    return ESP_OK;
}

static void on_info_check(const app_event_t *evt, void *ctx)
{
    /* 根据资料完整性进入联网、配网或等待外部烧录流程。 */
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
#if DEV_INFO_SEED_DEFAULTS
            /* 无外部 MCU 烧录身份时灌默认值,再按新状态走配网/连云流程。 */
            if (dev_info_ensure_defaults() == ESP_OK) {
                st = dev_info_check();
            }
            if (st == DEV_INFO_OK) {
                joyinside_log_info(TAG, "Info check: defaults applied, connecting Wi-Fi");
                app_event_post(APP_EVT_WIFI_CONNECT_START);
            } else if (st == DEV_INFO_NO_WIFI || st == DEV_INFO_NO_XIOT_INFO) {
                joyinside_log_info(TAG, "Info check: needs provisioning (status %d), starting BLE", (int)st);
                app_event_post(APP_EVT_BLE_START);
            } else {
                joyinside_log_warn(TAG, "Info check: still waiting for UART provisioning info (status %d)", (int)st);
            }
#else
            /* 默认不灌默认身份:身份由外部 MCU 经 WRITE_PID 烧录,空片等待 UART。 */
            joyinside_log_warn(TAG, "Info check: waiting for UART provisioning info (status %d)", (int)st);
#endif
            break;
        default:
            joyinside_log_err(TAG, "Info check failed: unexpected status %d", (int)st);
            break;
    }
}

static esp_err_t svc_dev_info_init(void *ctx)
{
    /* 订阅设备资料检查事件。 */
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
    /* 返回设备资料服务注册信息。 */
    return &s_service;
}
