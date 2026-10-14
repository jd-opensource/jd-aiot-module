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
#include "wifi_manager.h"

static const char *TAG = "svc_ble"; /* 日志模块标签。 */

#define BLE_DEFAULT_CONFIG_URL \
    "https://api.m.jd.com/api?functionId=V1_xiot_getPublicConfig&appid=jdsmart-device-iot"

#define BLE_DID_MAX      64
#define BLE_DEV_NAME_MAX 32

/* 配网看门狗：30 分钟未收到凭据则停止广播并提示失败。
 * 对应旧版 conf_timer；模块私有、单次触发，成功或显式停止时关闭。
 */
#define BLE_CONFIG_TIMEOUT_MS (30U * 60U * 1000U)

static esp_timer_handle_t s_config_timer; /* 模块私有的单次配网超时定时器。 */
static bool s_provisioning;               /* 配网流程是否持有 BLE 主机并正在广播。 */

/**
 * @brief 查询 BLE 配网广播是否正在运行。
 *
 * @return 正在配网返回 true，否则返回 false。
 */
bool svc_ble_is_provisioning(void)
{
    return s_provisioning;
}

/**
 * @brief 在 NimBLE 任务中校验并保存收到的配网数据。
 *
 * @param[in] usr_data NimBLE 用户数据，当前无需读取。
 * @param[in] server_url 配置请求地址，可为空。
 * @param[in] cert_token 一次性证书令牌，可为空。
 * @param[in] ssid Wi-Fi 名称，不可为空。
 * @param[in] psk Wi-Fi 密码，为空时按空字符串保存。
 * @param[in] timestamp 毫秒时间戳字符串，可为空。
 * @param[in] raw_param NimBLE 原始参数，当前无需读取。
 * @return 无。
 */
static void on_ble_config(void *usr_data,
                          const char *server_url,
                          const char *cert_token,
                          const char *ssid,
                          const char *psk,
                          const char *timestamp,
                          void *raw_param)
{
    (void)usr_data;
    (void)raw_param;

    /* SSID 为空时忽略无效配网数据。 */
    if (ssid == NULL)
    {
        joyinside_log_err(TAG, "Config: received null SSID, ignoring");
        return;
    }

    /* SSID 写入失败时终止本次配置。 */
    if (dev_info_set(KV_SSID, ssid, (int)strlen(ssid) + 1) != ESP_OK)
    {
        joyinside_log_err(TAG, "Config: save ssid failed");
        return;
    }

    const char *pw = (psk != NULL) ? psk : ""; /* 待保存的 Wi-Fi 密码，空参数转换为空字符串。 */

    /* 密码写入失败时回滚已保存的 SSID。 */
    if (dev_info_set(KV_PSK, pw, (int)strlen(pw) + 1) != ESP_OK)
    {
        joyinside_log_err(TAG, "Config: save psk failed, rolling back ssid");
        (void)dev_info_del(KV_SSID);
        return;
    }

    const char *url = (server_url != NULL) ? server_url : BLE_DEFAULT_CONFIG_URL; /* 待保存的配置请求地址。 */

    /* 配置请求地址写入失败不阻断后续激活流程。 */
    if (dev_info_set(KV_CONFIG_REQUEST_URL, url, (int)strlen(url) + 1) != ESP_OK)
    {
        joyinside_log_warn(TAG, "Config: save config url failed (non-fatal, idempotent)");
    }

    /* 收到一次性证书令牌时尝试保存。 */
    if (cert_token != NULL)
    {
        /* 令牌写入失败时仅记录告警并延后激活。 */
        if (dev_info_set(KV_CERT_TOKEN, cert_token, (int)strlen(cert_token) + 1) != ESP_OK)
        {
            joyinside_log_warn(TAG, "Config: save cert_token failed (non-fatal, activation deferred)");
        }
    }

    /* 收到时间戳时校验并同步系统时间。 */
    if (timestamp != NULL)
    {
        /* 首字符小于 '0' 或大于 '9' 时拒绝无效时间戳。 */
        if (timestamp[0] < '0' || timestamp[0] > '9')
        {
            joyinside_log_warn(TAG, "Config: invalid timestamp '%s'", timestamp);
        }
        /* 首字符为数字时解析毫秒时间戳。 */
        else
        {
            uint64_t ms = strtoull(timestamp, NULL, 10); /* 配网端下发的 Unix 毫秒时间戳。 */
            struct timeval tv =                         /* 转换后的系统时间。 */
            {
                .tv_sec = (time_t)(ms / 1000U),
                .tv_usec = (suseconds_t)((ms % 1000U) * 1000U),
            };

            /* 系统时间设置失败时记录告警但继续完成配网。 */
            if (settimeofday(&tv, NULL) != 0)
            {
                joyinside_log_warn(TAG, "Config: settimeofday failed");
            }
        }
    }

    joyinside_log_info(TAG, "Config received for ssid '%s'; re-checking provisioning", ssid);
    (void)drv_us673_play_prompt("config_connecting.mp3");

    /* 超时定时器已创建时停止本轮配网看门狗。 */
    if (s_config_timer != NULL)
    {
        esp_timer_stop(s_config_timer);
    }

    /* 在 Wi-Fi 连接前停止 BLE 广播，再重新检查资料。 */
    app_event_post(APP_EVT_BLE_STOP);
    app_event_post(APP_EVT_INFO_CHECK);
}

/**
 * @brief 读取设备身份并启动 BLE 配网广播。
 *
 * @param[in] evt BLE 启动事件，当前无需读取。
 * @param[in] ctx 服务上下文，当前无需读取。
 * @return 无。
 */
static void on_ble_start(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;

    /* 配网广播已在运行时忽略重复的启动请求，避免恢复出厂后对端重写身份(0x0201)触发的第二次资料检查重播配网提示音。 */
    if (s_provisioning)
    {
        joyinside_log_info(TAG, "Start ignored: provisioning already running");
        return;
    }

    uint8_t mac[6] = /* Wi-Fi STA MAC 地址，用于生成广播名称。 */
    {
        0
    };

    /* Wi-Fi STA MAC 读取失败时终止广播启动。 */
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK)
    {
        joyinside_log_err(TAG, "Start: read MAC failed");
        return;
    }

    /* MAC 读取成功后标记配网广播正在运行，用于忽略重复的启动请求。 */
    s_provisioning = true;

    char did_buf[BLE_DID_MAX] = /* 存放 NVS 中的设备 DID。 */
    {
        0
    };
    const char *did = NULL;          /* 广播使用的 DID，未配网时保持空值以沿用旧协议的 0x02 标志。 */
    uint32_t pid = 0;                /* 广播携带的设备产品 ID。 */
    uint16_t model_id = 0;           /* 广播携带的设备型号 ID。 */

    /* DID 读取成功且内容非空时用于广播。 */
    if (dev_info_get(KV_DEV_DID, did_buf, sizeof(did_buf)) == ESP_OK && did_buf[0] != '\0')
    {
        did = did_buf;
    }
    /* DID 缺失或为空时按未配网设备广播。 */
    else
    {
        joyinside_log_warn(TAG, "Start: no stored DID, advertising as unprovisioned");
    }

    /* PID 读取失败时保留零值广播。 */
    if (dev_info_get(KV_DEV_PID, (char *)&pid, sizeof(pid)) != ESP_OK)
    {
        joyinside_log_warn(TAG, "Start: no stored PID");
    }

    /* 型号 ID 读取失败时保留零值广播。 */
    if (dev_info_get(KV_DEV_MODEL_ID, (char *)&model_id, sizeof(model_id)) != ESP_OK)
    {
        joyinside_log_warn(TAG, "Start: no stored model_id");
    }

    char dev_name[BLE_DEV_NAME_MAX]; /* 根据 MAC 生成的 BLE 广播设备名。 */

    snprintf(dev_name,
             sizeof(dev_name),
             "JD.IoT.%02x%02x%02x%02x%02x%02x",
             mac[0],
             mac[1],
             mac[2],
             mac[3],
             mac[4],
             mac[5]);

    joyinside_log_info(TAG,
                       "Start BLE provisioning as '%s' (pid=%lu model=%u did='%s')",
                       dev_name,
                       (unsigned long)pid,
                       (unsigned)model_id,
                       did ? did : "(none)");

    /* 广播前启动附近热点周期扫描，供 APP 通过 0x28 查询配网候选列表。
       扫描失败不影响配网流程，仅记录日志。 */
    if (wifi_manager_scan_start() != ESP_OK)
    {
        joyinside_log_warn(TAG, "Start: nearby Wi-Fi scan start failed");
    }

    /* 广播前播放提示音，告知用户设备可配网。 */
    (void)drv_us673_play_prompt("please_connect.mp3");

    nimble_app_set_cb(on_ble_config, NULL, 0);
    nimble_app_start(dev_name, did, mac, pid, model_id);

    /* 超时定时器已创建时启动本轮配网看门狗。 */
    if (s_config_timer != NULL)
    {
        esp_err_t tret = esp_timer_start_once(s_config_timer, BLE_CONFIG_TIMEOUT_MS * 1000ULL); /* 定时器启动结果。 */

        /* 看门狗启动失败时记录告警。 */
        if (tret != ESP_OK)
        {
            joyinside_log_warn(TAG, "Start: config timeout timer arm failed: %s", esp_err_to_name(tret));
        }
    }
}

/**
 * @brief 停止配网广播并关闭本轮超时看门狗。
 *
 * @param[in] evt BLE 停止事件，当前无需读取。
 * @param[in] ctx 服务上下文，当前无需读取。
 * @return 无。
 */
static void on_ble_stop(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;

    s_provisioning = false;

    joyinside_log_info(TAG, "Stop BLE provisioning");

    /* 配网结束即停止附近热点扫描，避免与随后的连接过程互相干扰。 */
    wifi_manager_scan_stop();

    /* 超时定时器已创建时先停表，避免迟到的超时事件。 */
    if (s_config_timer != NULL)
    {
        esp_timer_stop(s_config_timer);
    }

    nimble_app_stop();
}

/**
 * @brief 处理配网超时并投递 BLE 停止事件。
 *
 * @param[in] arg 定时器用户参数，当前无需读取。
 * @return 无。
 * @note 具体清理由事件分发任务中的 on_ble_stop 完成。
 */
static void on_config_timeout(void *arg)
{
    (void)arg;

    joyinside_log_warn(TAG,
                       "Provisioning timed out after %u min; stopping BLE",
                       (unsigned)(BLE_CONFIG_TIMEOUT_MS / 60000U));
    (void)drv_us673_play_prompt("wifi_connect_failed.mp3");
    app_event_post(APP_EVT_BLE_STOP);
}

/**
 * @brief 订阅配网启停事件并创建超时看门狗。
 *
 * @param[in] ctx 传递给配网事件回调的服务上下文。
 * @return 成功返回 ESP_OK，否则返回事件订阅或定时器创建错误。
 */
static esp_err_t svc_ble_init(void *ctx)
{
    esp_err_t ret = app_event_subscribe(APP_EVT_BLE_START, on_ble_start, ctx); /* 当前初始化步骤结果。 */

    /* BLE 启动事件订阅失败时终止初始化。 */
    if (ret != ESP_OK)
    {
        joyinside_log_err(TAG, "Init failed: subscribe BLE_START error %s", esp_err_to_name(ret));
        return ret;
    }

    ret = app_event_subscribe(APP_EVT_BLE_STOP, on_ble_stop, ctx);

    /* BLE 停止事件订阅失败时终止初始化。 */
    if (ret != ESP_OK)
    {
        joyinside_log_err(TAG, "Init failed: subscribe BLE_STOP error %s", esp_err_to_name(ret));
        return ret;
    }

    const esp_timer_create_args_t timer_args = /* 常驻并按配网轮次启停的超时定时器参数。 */
    {
        .callback = on_config_timeout,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "ble_conf_to",
    };

    ret = esp_timer_create(&timer_args, &s_config_timer);

    /* 超时定时器创建失败时终止初始化。 */
    if (ret != ESP_OK)
    {
        joyinside_log_err(TAG, "Init failed: create config timeout timer: %s", esp_err_to_name(ret));
        return ret;
    }

    joyinside_log_info(TAG,
                       "Init 'svc_ble': provisioning ready (timeout %u min)",
                       (unsigned)(BLE_CONFIG_TIMEOUT_MS / 60000U));
    return ESP_OK;
}

static const app_service_t s_service = /* BLE 配网服务生命周期描述符。 */
{
    .name = "svc_ble",
    .init = svc_ble_init,
    .start = NULL,
    .stop = NULL,
    .deinit = NULL,
    .ctx = NULL,
};

/**
 * @brief 获取 BLE 配网服务注册信息。
 *
 * @return BLE 配网服务生命周期描述符。
 */
const app_service_t *svc_ble_service(void)
{
    return &s_service;
}
