#include "svc_dev_info.h"
#include "app_event.h"
#include "app_mem.h"

#include <string.h>

#include "joyinside_log.h"

#include "joyinside_kv.h"

#define DEV_INFO_STR_MAX 1024

static const char *TAG = "svc_dev_info"; /* 日志模块标签。 */

/* 内置默认产品身份灌入开关。
 * 默认 0：身份一律由外部 MCU 经 WRITE_PID(0x0201) 烧录，空片只等待 UART；
 * 演示版或无 MCU 板卡时置 1：开机自动灌入下方默认身份进入配网或连云流程。
 */
#define DEV_INFO_SEED_DEFAULTS 0

/* 无外部 MCU 烧录时的默认产品身份，来自工厂 WRITE_PID 命令 0x0201。 */
#define DEFAULT_DEV_PID          14776067
#define DEFAULT_ACCESSKEY_ID     "bfffdef5c2ea4f05aa175cfd"
#define DEFAULT_ACCESSKEY_SECRET "a509b775092643eab6a4fb7a791214a7"
#define DEFAULT_APPID            "11669"
#define DEFAULT_VENDORID         "100294"
#define DEFAULT_FEATURE_VERSION  1
#define DEFAULT_MODEL_ID         0

/**
 * @brief 从 NVS 读取键值，失败时不改动调用方缓冲区。
 *
 * @param[in] key NVS 键名。
 * @param[out] buf 目标缓冲区。
 * @param[in] len 缓冲区容量。
 * @return 成功返回 ESP_OK，否则返回参数、内存或键不存在错误。
 */
esp_err_t dev_info_get(const char *key, char *buf, int len)
{
    /* 缓冲区无效或容量非正时拒绝读取。 */
    if (!buf || len <= 0)
    {
        joyinside_log_err(TAG, "Get failed: buf NULL or len <= 0");
        return ESP_ERR_INVALID_ARG;
    }

    char *tmp = (char *)app_mem_alloc(len); /* 暂存 NVS 读取结果，避免失败时改动调用方缓冲区。 */

    /* 临时缓冲区分配失败时返回内存错误。 */
    if (!tmp)
    {
        joyinside_log_err(TAG, "Get '%s' failed: OOM for %d bytes", key, len);
        return ESP_ERR_NO_MEM;
    }

    int glen = len;                              /* 输入缓冲区容量并接收实际读取长度。 */
    int ret = joyinside_kv_get(key, tmp, &glen); /* 底层键值读取结果。 */

    /* 仅在底层读取成功时复制结果。 */
    if (ret == ESP_OK)
    {
        memcpy(buf, tmp, glen);

        /* 实际长度小于容量时补结束符，避免改写定长二进制值。 */
        if (glen < len)
        {
            buf[glen] = '\0';
        }
    }

    app_mem_free(tmp);
    return (ret == ESP_OK) ? ESP_OK : ESP_ERR_NOT_FOUND;
}

/**
 * @brief 将调用方数据复制后写入 NVS。
 *
 * @param[in] key NVS 键名。
 * @param[in] buf 待写入的数据。
 * @param[in] len 待写入的数据长度。
 * @return 成功返回 ESP_OK，否则返回参数、内存或写入错误。
 */
esp_err_t dev_info_set(const char *key, const void *buf, int len)
{
    /* 数据缓冲区无效或长度非正时拒绝写入。 */
    if (!buf || len <= 0)
    {
        joyinside_log_err(TAG, "Set failed: buf NULL or len <= 0");
        return ESP_ERR_INVALID_ARG;
    }

    char *tmp = (char *)app_mem_alloc(len); /* 暂存调用方数据，供底层键值接口写入。 */

    /* 临时缓冲区分配失败时返回内存错误。 */
    if (!tmp)
    {
        joyinside_log_err(TAG, "Set '%s' failed: OOM for %d bytes", key, len);
        return ESP_ERR_NO_MEM;
    }

    memcpy(tmp, buf, len);
    int ret = joyinside_kv_set(key, tmp, len); /* 底层键值写入结果。 */

    app_mem_free(tmp);
    return (ret == ESP_OK) ? ESP_OK : ESP_FAIL;
}

/**
 * @brief 从 NVS 删除指定键值。
 *
 * @param[in] key NVS 键名。
 * @return 删除成功或键不存在返回 ESP_OK，否则返回参数或删除错误。
 */
esp_err_t dev_info_del(const char *key)
{
    /* 键名为空时拒绝删除。 */
    if (!key)
    {
        joyinside_log_err(TAG, "Del failed: key NULL");
        return ESP_ERR_INVALID_ARG;
    }

    int ret = joyinside_kv_del(key); /* 底层键值删除结果。 */

    return (ret == ESP_OK) ? ESP_OK : ESP_FAIL;
}

/**
 * @brief 按身份、网络和云端配置顺序检查设备资料完整性。
 *
 * @return 设备资料的首个缺失状态，资料完整时返回 DEV_INFO_OK。
 */
dev_info_status_t dev_info_check(void)
{
    char *tmp = (char *)app_mem_alloc(DEV_INFO_STR_MAX); /* 复用的 NVS 值检查缓冲区。 */

    /* 检查缓冲区分配失败时返回未知异常。 */
    if (!tmp)
    {
        joyinside_log_err(TAG, "Check failed: OOM");
        return DEV_INFO_UNKNOWN;
    }

    dev_info_status_t status = DEV_INFO_UNKNOWN; /* 当前资料检查结果。 */

    /* 应用 ID、访问密钥 ID、访问密钥或厂商 ID 任一缺失时，身份资料不完整。 */
    if (dev_info_get(KV_JOYINSIDE_APPID, tmp, DEV_INFO_STR_MAX) != ESP_OK ||
        dev_info_get(KV_JOYINSIDE_AK_ID, tmp, DEV_INFO_STR_MAX) != ESP_OK ||
        dev_info_get(KV_JOYINSIDE_AK_SECRET, tmp, DEV_INFO_STR_MAX) != ESP_OK ||
        dev_info_get(KV_JOYINSIDE_VENDORID, tmp, DEV_INFO_STR_MAX) != ESP_OK)
    {
        status = DEV_INFO_NO_JOYINSIDE;
        goto done;
    }

    /* Wi-Fi 名称缺失时需要进入配网。 */
    if (dev_info_get(KV_SSID, tmp, DEV_INFO_STR_MAX) != ESP_OK)
    {
        status = DEV_INFO_NO_WIFI;
        goto done;
    }

    /* 产品 ID 缺失时等待产品身份烧录。 */
    if (dev_info_get(KV_DEV_PID, tmp, DEV_INFO_STR_MAX) != ESP_OK)
    {
        status = DEV_INFO_NO_XIOT_PID;
        goto done;
    }

    /* 配置请求地址缺失时需要进入配网。 */
    if (dev_info_get(KV_CONFIG_REQUEST_URL, tmp, DEV_INFO_STR_MAX) != ESP_OK)
    {
        status = DEV_INFO_NO_XIOT_INFO;
        goto done;
    }

    status = DEV_INFO_OK;

done:
    app_mem_free(tmp);
    return status;
}

/**
 * @brief PID 缺失时写入内置默认产品身份，已有 PID 时不覆盖。
 *
 * @return 成功返回 ESP_OK，NVS 写入失败返回 ESP_FAIL。
 */
esp_err_t dev_info_ensure_defaults(void)
{
    int pid = 0; /* 已存或待写入的设备产品 ID。 */

    /* PID 已存在时保留当前产品身份。 */
    if (dev_info_get(KV_DEV_PID, (char *)&pid, sizeof(pid)) == ESP_OK)
    {
        return ESP_OK;
    }

    pid = DEFAULT_DEV_PID;
    uint8_t feature_ver = DEFAULT_FEATURE_VERSION; /* 待写入的默认功能版本。 */
    uint16_t model_id = DEFAULT_MODEL_ID;           /* 待写入的默认设备型号 ID。 */

    joyinside_log_info(TAG, "No product info; seeding built-in defaults");

    /* 应用 ID、访问密钥 ID、访问密钥、厂商 ID、功能版本、型号或 PID 任一写入失败时返回失败。
     * PID 最后写入，使下次调用可在前置键写入不完整时整体重灌。
     */
    if (dev_info_set(KV_JOYINSIDE_APPID, DEFAULT_APPID, (int)strlen(DEFAULT_APPID)) != ESP_OK ||
        dev_info_set(KV_JOYINSIDE_AK_ID, DEFAULT_ACCESSKEY_ID, (int)strlen(DEFAULT_ACCESSKEY_ID)) != ESP_OK ||
        dev_info_set(KV_JOYINSIDE_AK_SECRET, DEFAULT_ACCESSKEY_SECRET, (int)strlen(DEFAULT_ACCESSKEY_SECRET)) != ESP_OK ||
        dev_info_set(KV_JOYINSIDE_VENDORID, DEFAULT_VENDORID, (int)strlen(DEFAULT_VENDORID)) != ESP_OK ||
        dev_info_set(KV_DEV_FEATURE_VERSION, &feature_ver, sizeof(feature_ver)) != ESP_OK ||
        dev_info_set(KV_DEV_MODEL_ID, &model_id, sizeof(model_id)) != ESP_OK ||
        dev_info_set(KV_DEV_PID, &pid, sizeof(pid)) != ESP_OK)
    {
        joyinside_log_err(TAG, "Seeding default product info failed");
        return ESP_FAIL;
    }

    return ESP_OK;
}

/**
 * @brief 处理资料检查事件并触发联网、配网或等待烧录流程。
 *
 * @param[in] evt 资料检查事件，当前无需读取。
 * @param[in] ctx 服务上下文，当前无需读取。
 * @return 无。
 */
static void on_info_check(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;

    dev_info_status_t st = dev_info_check(); /* 当前设备资料完整性状态。 */

    switch (st)
    {
        /* 资料完整时开始连接 Wi-Fi。 */
        case DEV_INFO_OK:
            joyinside_log_info(TAG, "Info check: provisioned, connecting Wi-Fi");
            app_event_post(APP_EVT_WIFI_CONNECT_START);
            break;

        /* Wi-Fi 或配置请求地址缺失时启动 BLE 配网。 */
        case DEV_INFO_NO_WIFI:
        case DEV_INFO_NO_XIOT_INFO:
            joyinside_log_info(TAG, "Info check: needs provisioning (status %d), starting BLE", (int)st);
            app_event_post(APP_EVT_BLE_START);
            break;

        /* 产品身份缺失时按构建配置灌入默认值或等待 UART 烧录。 */
        case DEV_INFO_NO_JOYINSIDE:
        case DEV_INFO_NO_XIOT_PID:
#if DEV_INFO_SEED_DEFAULTS
            /* 默认身份写入成功时重新检查资料状态。 */
            if (dev_info_ensure_defaults() == ESP_OK)
            {
                st = dev_info_check();
            }

            /* 默认身份写入后资料完整时开始连接 Wi-Fi。 */
            if (st == DEV_INFO_OK)
            {
                joyinside_log_info(TAG, "Info check: defaults applied, connecting Wi-Fi");
                app_event_post(APP_EVT_WIFI_CONNECT_START);
            }
            /* 默认身份具备，但 Wi-Fi 或配置请求地址任一缺失时启动 BLE 配网。 */
            else if (st == DEV_INFO_NO_WIFI || st == DEV_INFO_NO_XIOT_INFO)
            {
                joyinside_log_info(TAG, "Info check: needs provisioning (status %d), starting BLE", (int)st);
                app_event_post(APP_EVT_BLE_START);
            }
            /* 默认身份处理后仍缺少其他资料时继续等待 UART 烧录。 */
            else
            {
                joyinside_log_warn(TAG, "Info check: still waiting for UART provisioning info (status %d)", (int)st);
            }
#else
            /* 默认不灌入身份，空片等待外部 MCU 经 WRITE_PID 烧录。 */
            joyinside_log_warn(TAG, "Info check: waiting for UART provisioning info (status %d)", (int)st);
#endif
            break;

        /* 未知资料状态按检查失败处理。 */
        default:
            joyinside_log_err(TAG, "Info check failed: unexpected status %d", (int)st);
            break;
    }
}

/**
 * @brief 初始化设备资料服务并订阅资料检查事件。
 *
 * @param[in] ctx 传递给资料检查事件回调的服务上下文。
 * @return ESP_OK。
 */
static esp_err_t svc_dev_info_init(void *ctx)
{
    app_event_subscribe(APP_EVT_INFO_CHECK, on_info_check, ctx);
    joyinside_log_info(TAG, "Init 'svc_dev_info': provisioning check subscribed");
    return ESP_OK;
}

static const app_service_t s_service = /* 设备资料服务生命周期描述符。 */
{
    .name = "svc_dev_info",
    .init = svc_dev_info_init,
    .start = NULL,
    .stop = NULL,
    .deinit = NULL,
    .ctx = NULL,
};

/**
 * @brief 获取设备资料服务的生命周期注册描述符。
 *
 * @return 设备资料服务生命周期描述符。
 */
const app_service_t *svc_dev_info_service(void)
{
    return &s_service;
}
