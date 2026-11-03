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

/* ============================ BLE 配网服务 框架卡 =========================
 * 职责：管配网广播的启停，把收到的配网数据写进 Flash，30 分钟收不到就放弃。
 *
 *   来源（入口 3）                  关键链路（本模块）                      去向（出口 3）
 * ① APP_EVT_BLE_START ─► on_ble_start ─► 读身份并拼广播名 ─► nimble_app_start ► BLE 广播
 * ② NimBLE 配网回调 ─► on_ble_config ─► 存 SSID/口令/配置地址/令牌 ─────────► Flash
 * ③ APP_EVT_BLE_STOP ─► on_ble_stop ──► 停扫描、停看门狗、停广播
 *
 * [前置条件] SSID 为空的配网数据不收；已经在广播时忽略重复启动请求
 * 时序：BLE_START → 广播 → 收到凭据 → BLE_STOP + INFO_CHECK → 连 WiFi
 * 文件职责：svc_ble.c
 * ======================================================================== */

static const char *TAG = "svc_ble";       /* 日志模块标签。 */

#define BLE_DEFAULT_CONFIG_URL \
    "https://api.m.jd.com/api?functionId=V1_xiot_getPublicConfig&appid=jdsmart-device-iot"

#define BLE_DID_MAX                       64
#define BLE_DEV_NAME_MAX                  32

/* 配网看门狗：30 分钟未收到凭据则停止广播并提示失败。
 * 对应旧版 conf_timer；模块私有、单次触发，成功或显式停止时关闭。
 */
#define BLE_CONFIG_TIMEOUT_MS             (30U * 60U * 1000U)

/* 本轮 BLE 广播要用的设备身份和广播名。 */
typedef struct
{
    uint8_t  mac[6];                     /* Wi-Fi STA MAC，用来生成广播名 */
    char     did[BLE_DID_MAX];           /* Flash 里的设备 DID，未配网时为空 */
    uint32_t pid;                        /* 广播带的产品 ID */
    uint16_t model_id;                   /* 广播带的型号 ID */
    char     dev_name[BLE_DEV_NAME_MAX]; /* 广播设备名 */
} ble_broadcast_t;

static esp_timer_handle_t s_config_timer; /* 模块私有的单次配网超时定时器。 */
static bool s_provisioning;               /* 配网流程是否持有 BLE 主机并正在广播。 */

/* 入口前向声明：服务描述符引用它，定义在文件末尾。 */
static esp_err_t svc_ble_init(void *ctx);

static const app_service_t s_service = /* BLE 配网服务的回调与上下文。 */
{
    .name = "svc_ble",
    .init = svc_ble_init,
    .start = NULL,
    .stop = NULL,
    .deinit = NULL,
    .ctx = NULL,
};

/**
 * @brief 查询 BLE 配网广播是否正在运行。
 *
 * @return 正在配网返回 true，否则返回 false。
 */
bool svc_ble_is_provisioning(void)
{
    return s_provisioning;
}

/* 停本轮配网看门狗；定时器还没建起来时不用停。 */
static void ble_stop_config_timer(void)
{
    /* 前置条件：定时器没创建时没有可停的计时。 */
    if (s_config_timer == NULL)
    {
        return;
    }
    esp_timer_stop(s_config_timer);
}

/* 启动本轮配网看门狗：30 分钟收不到凭据就停广播并提示失败。 */
static void ble_arm_config_timeout(void)
{
    /* 前置条件：定时器没创建时，本轮没有超时看门狗。 */
    if (s_config_timer == NULL)
    {
        return;
    }

    esp_err_t err = esp_timer_start_once(s_config_timer, BLE_CONFIG_TIMEOUT_MS * 1000ULL); /* 启动结果 */

    /* 看门狗启动失败只告警，广播照常进行。 */
    if (err != ESP_OK)
    {
        joyinside_log_warn(TAG, "Start: config timeout timer arm failed: %s",
                           esp_err_to_name(err));
    }
}

/* 保存配网下发的 WiFi 名称和密码；密码写失败时回滚 SSID。 */
static bool ble_save_wifi_credentials(const char *ssid, const char *psk)
{
    const char *pw = (psk != NULL) ? psk : ""; /* 待保存的密码，空参数按空字符串存 */

    /* 前置条件：SSID 写失败时，本次配置作废。 */
    if (dev_info_set(KV_SSID, ssid, (int)strlen(ssid) + 1) != ESP_OK)
    {
        joyinside_log_err(TAG, "Config: save ssid failed");
        return false;
    }
    /* 前置条件：密码写失败时，回滚已经存下的 SSID。 */
    if (dev_info_set(KV_PSK, pw, (int)strlen(pw) + 1) != ESP_OK)
    {
        joyinside_log_err(TAG, "Config: save psk failed, rolling back ssid");
        (void)dev_info_del(KV_SSID);
        return false;
    }
    return true;
}

/* 保存配置请求地址；没下发就用默认地址，写失败只告警。 */
static void ble_save_config_url(const char *server_url)
{
    const char *url = (server_url != NULL) ? server_url : BLE_DEFAULT_CONFIG_URL; /* 待保存的地址 */

    /* 地址写失败不阻断后续激活流程。 */
    if (dev_info_set(KV_CONFIG_REQUEST_URL, url, (int)strlen(url) + 1) != ESP_OK)
    {
        joyinside_log_warn(TAG, "Config: save config url failed (non-fatal, idempotent)");
    }
}

/* 保存一次性证书令牌；写失败只告警，激活会延后。 */
static void ble_save_cert_token(const char *cert_token)
{
    /* 前置条件：没下发令牌时不用保存。 */
    if (cert_token == NULL)
    {
        return;
    }
    if (dev_info_set(KV_CERT_TOKEN, cert_token, (int)strlen(cert_token) + 1) != ESP_OK)
    {
        joyinside_log_warn(TAG, "Config: save cert_token failed (non-fatal, activation deferred)");
    }
}

/* 用配网下发的时间戳校准系统时间；格式不对只告警。 */
static void ble_apply_timestamp(const char *timestamp)
{
    struct timeval tv; /* 换算出来的系统时间 */

    /* 前置条件：没下发时间戳时不用校准。 */
    if (timestamp == NULL)
    {
        return;
    }
    /* 前置条件：首字符不是数字时，这个时间戳不可信。 */
    if (timestamp[0] < '0' || timestamp[0] > '9')
    {
        joyinside_log_warn(TAG, "Config: invalid timestamp '%s'", timestamp);
        return;
    }

    uint64_t ms = strtoull(timestamp, NULL, 10); /* 配网端下发的 Unix 毫秒时间戳 */
    tv.tv_sec = (time_t)(ms / 1000U);
    tv.tv_usec = (suseconds_t)((ms % 1000U) * 1000U);
    /* 设置失败只告警，配网继续走完。 */
    if (settimeofday(&tv, NULL) != 0)
    {
        joyinside_log_warn(TAG, "Config: settimeofday failed");
    }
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

    /* 前置条件：SSID 为空时，这条配网数据无效。 */
    if (ssid == NULL)
    {
        joyinside_log_err(TAG, "Config: received null SSID, ignoring");
        return;
    }

    /* 第 1 步：先存 WiFi 凭据，存不下就整条作废。 */
    if (!ble_save_wifi_credentials(ssid, psk))
    {
        return;
    }

    /* 第 2 步：存配置地址和证书令牌，这两项失败只告警。 */
    ble_save_config_url(server_url);
    ble_save_cert_token(cert_token);

    /* 第 3 步：配网端给了时间戳就顺便校准系统时间。 */
    ble_apply_timestamp(timestamp);

    /* 第 4 步：播配网提示音，停看门狗，停广播并重新检查资料。 */
    joyinside_log_info(TAG, "Config received for ssid '%s'; re-checking provisioning", ssid);
    (void)drv_us673_play_prompt("config_connecting.mp3");
    ble_stop_config_timer();
    app_event_post(APP_EVT_BLE_STOP);
    app_event_post(APP_EVT_INFO_CHECK);
}

/* 起附近热点扫描、播配网提示音，然后开 BLE 广播。 */
static void ble_start_advertising(ble_broadcast_t *adv)
{
    /* 扫描供 APP 通过 0x28 查配网候选列表；失败不影响配网流程。 */
    if (wifi_manager_scan_start() != ESP_OK)
    {
        joyinside_log_warn(TAG, "Start: nearby Wi-Fi scan start failed");
    }
    /* 广播前先播提示音，告诉用户可以配网了。 */
    (void)drv_us673_play_prompt("please_connect.mp3");

    nimble_app_set_cb(on_ble_config, NULL, 0);
    nimble_app_start(adv->dev_name, adv->did[0] ? adv->did : NULL, adv->mac, adv->pid,
                     adv->model_id);
}

/* 读设备身份并拼广播名；读不到的字段按零值或空值继续广播。 */
static void ble_build_broadcast(ble_broadcast_t *adv)
{
    bool has_did = (dev_info_get(KV_DEV_DID, adv->did, sizeof(adv->did)) == ESP_OK); /* DID 读到没有 */

    /* DID 缺失或为空时，按未配网设备广播。 */
    if (!has_did || adv->did[0] == '\0')
    {
        joyinside_log_warn(TAG, "Start: no stored DID, advertising as unprovisioned");
    }
    /* PID 读不到时保留零值广播。 */
    if (dev_info_get(KV_DEV_PID, (char *)&adv->pid, sizeof(adv->pid)) != ESP_OK)
    {
        joyinside_log_warn(TAG, "Start: no stored PID");
    }
    /* 型号 ID 读不到时保留零值广播。 */
    if (dev_info_get(KV_DEV_MODEL_ID, (char *)&adv->model_id, sizeof(adv->model_id)) != ESP_OK)
    {
        joyinside_log_warn(TAG, "Start: no stored model_id");
    }

    snprintf(adv->dev_name, sizeof(adv->dev_name), "JD.IoT.%02x%02x%02x%02x%02x%02x", adv->mac[0],
             adv->mac[1], adv->mac[2], adv->mac[3], adv->mac[4], adv->mac[5]);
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
    ble_broadcast_t adv =
    {
        0
    }; /* 本轮广播要用的身份和广播名 */

    (void)evt;
    (void)ctx;

    /* 前置条件：已经在广播时忽略重复启动请求（恢复出厂后对端重写身份会再触发一次资料检查）。 */
    if (s_provisioning)
    {
        joyinside_log_info(TAG, "Start ignored: provisioning already running");
        return;
    }
    /* 前置条件：读不到 STA MAC 时，拼不出广播名。 */
    if (esp_read_mac(adv.mac, ESP_MAC_WIFI_STA) != ESP_OK)
    {
        joyinside_log_err(TAG, "Start: read MAC failed");
        return;
    }

    /* 第 1 步：标记配网开始，读身份并拼广播名。 */
    s_provisioning = true;
    ble_build_broadcast(&adv);
    joyinside_log_info(TAG, "Start BLE provisioning as '%s' (pid=%lu model=%u did='%s')",
                       adv.dev_name, (unsigned long)adv.pid, (unsigned)adv.model_id,
                       adv.did[0] ? adv.did : "(none)");

    /* 第 2 步：开广播，再启动配网看门狗。 */
    ble_start_advertising(&adv);
    ble_arm_config_timeout();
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

/* 订阅配网启停事件。 */
static esp_err_t svc_ble_subscribe_events(void *ctx)
{
    esp_err_t ret = app_event_subscribe(APP_EVT_BLE_START, on_ble_start, ctx); /* 订阅结果 */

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
    }
    return ret;
}

/* 创建配网看门狗定时器：常驻一个，按配网轮次启停。 */
static esp_err_t svc_ble_create_config_timer(void)
{
    const esp_timer_create_args_t timer_args =
    {
        .callback = on_config_timeout,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "ble_conf_to",
    };
    esp_err_t ret = esp_timer_create(&timer_args, &s_config_timer); /* 定时器创建结果 */

    /* 定时器创建失败时终止初始化。 */
    if (ret != ESP_OK)
    {
        joyinside_log_err(TAG, "Init failed: create config timeout timer: %s",
                          esp_err_to_name(ret));
    }
    return ret;
}

/**
 * @brief 订阅配网启停事件并创建超时看门狗。
 *
 * @param[in] ctx 传递给配网事件回调的服务上下文。
 * @return 成功返回 ESP_OK，否则返回事件订阅或定时器创建错误。
 */
static esp_err_t svc_ble_init(void *ctx)
{
    esp_err_t ret = svc_ble_subscribe_events(ctx); /* 订阅结果 */

    /* 前置条件：事件订阅失败时，不再建定时器。 */
    if (ret != ESP_OK)
    {
        return ret;
    }

    ret = svc_ble_create_config_timer();
    /* 前置条件：定时器创建失败时终止初始化。 */
    if (ret != ESP_OK)
    {
        return ret;
    }

    joyinside_log_info(TAG, "Init 'svc_ble': provisioning ready (timeout %u min)",
                       (unsigned)(BLE_CONFIG_TIMEOUT_MS / 60000U));
    return ESP_OK;
}

/**
 * @brief 获取 BLE 配网服务注册信息。
 *
 * @return BLE 配网服务描述符。
 */
const app_service_t *svc_ble_service(void)
{
    return &s_service;
}
