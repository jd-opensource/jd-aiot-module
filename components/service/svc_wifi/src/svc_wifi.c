#include "svc_wifi.h"
#include "app_event.h"

#include <stdint.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "joyinside_log.h"
#include "joyinside_time.h"
#include "esp_sntp.h"

#include "wifi_manager.h"
#include "svc_dev_info.h"

/* ============================ Wi-Fi 服务 框架卡 ============================
 * 职责：把 Wi-Fi 管理器事件翻译成应用事件，并负责 SNTP 校时。
 *
 *   来源（入口 3）                    关键链路（本模块）                    去向（出口 2）
 * ① WiFi 管理器回调 ─► on_wifi_event ─┬─[拿到 IP]─► sntp_start_once ──────► SNTP
 *                                    └─► 投递 NET_READY / WIFI_NOT_READY ► 事件总线
 * ② APP_EVT_WIFI_CONNECT_START ─► on_connect_start ─► 读 Flash 凭据 ─► wifi_manager_connect
 * ③ APP_EVT_IOT_CLOUD_CONNECTED ─► on_iot_cloud_connected ─[本地时间无效]─► 重启 SNTP
 *
 * 时序：init 订阅 2 个事件 → 收到连接请求 → 关联 AP → 拿到 IP → 校时 → 投递 NET_READY
 * 文件职责：svc_wifi.c Wi-Fi 事件转换与校时
 * ========================================================================= */

/* Wi-Fi 服务日志标签。 */
static const char *TAG = "svc_wifi";

/* SNTP 是主动时间源，与 BLE settimeofday / AT TIME_SYNC 被动校时并行；
 * 每次同步后投递 APP_EVT_NTP_SYNCED。
 */
#define SNTP_SERVER         "ntp4.aliyun.com"
#define SNTP_RESYNC_MS      (3600 * 1000) /* 1 小时 */
/* SSID 最长 32 字节，缓冲区要留 1 字节给结尾空字符（BLE 配网按 strlen+1 写入 Flash）。 */
#define WIFI_SSID_MAX_BYTES (32 + 1)
/* WPA 口令最长 64 字节，缓冲区要留 1 字节给结尾空字符（BLE 配网按 strlen+1 写入 Flash）。 */
#define WIFI_PSK_MAX_BYTES  (64 + 1)

/* 记录 SNTP 客户端是否已经初始化。 */
static bool s_sntp_started;

/* 入口前向声明：服务描述符引用它，定义在文件末尾。 */
static esp_err_t svc_wifi_init(void *ctx);

/* Wi-Fi 服务的回调与上下文。 */
static const app_service_t s_service =
{
    .name = "svc_wifi",
    .init = svc_wifi_init,
    .start = NULL,
    .stop = NULL,
    .deinit = NULL,
    .ctx = NULL,
};

/**
 * @brief 应用 SNTP 时间并通过事件总线通知系统。
 *
 * @param tv SNTP 提供的待应用时间；为空时仅上报零时间戳。
 */
static void on_sntp_synced(struct timeval *tv)
{
    /* SNTP 提供有效时间时，将其写入系统时钟。 */
    if (tv)
    {
        settimeofday(tv, NULL);
    }

    /* 保存同步时间对应的本地日历时间。 */
    struct tm tm_now =
    {
        0
    };
    /* 保存本次同步的秒级时间戳。 */
    time_t sync_time = tv ? tv->tv_sec : 0;
    localtime_r(&sync_time, &tm_now);
    /* 保存用于日志输出的格式化时间文本。 */
    char buf[32] =
    {
        0
    };
    strftime(buf, sizeof(buf), "%c", &tm_now);
    joyinside_log_info(TAG, "SNTP time synced: %s", buf);
    /* 保存事件总线使用的无符号时间戳。 */
    uint64_t now = (uint64_t)sync_time;
    /* SNTP 任务中仅投递非阻塞事件。 */
    app_event_post_data(APP_EVT_NTP_SYNCED, &now, sizeof(now));
}

/**
 * @brief 首次初始化 SNTP，后续调用仅触发重新同步。
 */
static void sntp_start_once(void)
{
    /* SNTP 已初始化时，仅重启同步以刷新网络恢复后的时间。 */
    if (s_sntp_started)
    {
        esp_sntp_restart();   /* Wi-Fi 重连后强制重新同步 */
        return;
    }

    setenv("TZ", "CST-8", 1);
    tzset();
    esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
    esp_sntp_set_sync_interval(SNTP_RESYNC_MS);
    esp_sntp_setservername(0, SNTP_SERVER);
    esp_sntp_set_time_sync_notification_cb(on_sntp_synced);
    esp_sntp_set_sync_mode(SNTP_SYNC_MODE_SMOOTH);
    esp_sntp_init();
    s_sntp_started = true;
    joyinside_log_info(TAG, "SNTP started (server=%s)", SNTP_SERVER);
}

/**
 * @brief 将 Wi-Fi 管理器状态转换为应用事件。
 *
 * @param evt Wi-Fi 管理器上报的状态事件。
 * @param ctx 回调上下文，本服务不使用。
 */
static void on_wifi_event(wifi_manager_event_t evt, void *ctx)
{
    (void)ctx;
    switch (evt)
    {
        /* 获取 IP 时启动校时并通知网络就绪。 */
        case WIFI_MGR_EVT_GOT_IP:
            joyinside_log_info(TAG, "Wi-Fi: got IP");
            sntp_start_once();
            app_event_post(APP_EVT_NET_READY);
            break;

        /* 完成 Wi-Fi 关联时仅记录状态。 */
        case WIFI_MGR_EVT_CONNECTED:
            joyinside_log_info(TAG, "Wi-Fi: associated");
            break;

        /* Wi-Fi 断开时通知网络未就绪。 */
        case WIFI_MGR_EVT_DISCONNECTED:
            joyinside_log_warn(TAG, "Wi-Fi: disconnected");
            app_event_post(APP_EVT_WIFI_NOT_READY);
            break;

        /* Wi-Fi 连接失败时通知网络未就绪。 */
        case WIFI_MGR_EVT_FAILED:
            joyinside_log_warn(TAG, "Wi-Fi: connect failed");
            app_event_post(APP_EVT_WIFI_NOT_READY);
            break;

        /* Wi-Fi 正在连接时保持网络未就绪状态。 */
        case WIFI_MGR_EVT_CONNECTING:
            app_event_post(APP_EVT_WIFI_NOT_READY);
            break;

        /* 忽略服务无需处理的其他事件。 */
        default:
            break;
    }
}

/**
 * @brief 控制云恢复后在本地时间无效时重启 SNTP 同步。
 *
 * @param evt 控制云连接事件，本回调无需读取事件数据。
 * @param ctx 订阅回调上下文，本回调不使用。
 */
static void on_iot_cloud_connected(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;
    /* 同时满足以下条件时重新校时：
     * 1. SNTP 客户端已经初始化；
     * 2. 当前本地时间仍然无效。
     */
    if (s_sntp_started && !joyinside_time_is_valid())
    {
        joyinside_log_info(TAG, "Control cloud restored, restarting SNTP");
        esp_sntp_restart();
    }
}

/* 用 Flash 里保存的凭据发起一次连接；没有保存 SSID 时返回 ESP_ERR_NOT_FOUND。 */
static esp_err_t wifi_connect_with_stored_credentials(void)
{
    char ssid[WIFI_SSID_MAX_BYTES] =
    {
        0
    }; /* 从 Flash 读出的 Wi-Fi 网络名称 */
    char psk[WIFI_PSK_MAX_BYTES] =
    {
        0
    }; /* 从 Flash 读出的接入密码 */
    bool has_psk = false; /* 是否读到了可用的接入密码 */

    /* 前置条件：没保存 SSID 时无法发起连接。 */
    if (dev_info_get(KV_SSID, ssid, sizeof(ssid)) != ESP_OK)
    {
        return ESP_ERR_NOT_FOUND;
    }

    has_psk = (dev_info_get(KV_PSK, psk, sizeof(psk)) == ESP_OK);
    joyinside_log_info(TAG, "Connect: associating with '%s'", ssid);
    return wifi_manager_connect(ssid, has_psk ? psk : NULL);
}

/**
 * @brief 使用 Flash 中保存的凭据响应 Wi-Fi 连接请求。
 *
 * @param evt Wi-Fi 连接启动事件，本回调无需读取事件数据。
 * @param ctx 订阅回调上下文，本回调不使用。
 */
static void on_connect_start(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;

    /* 前置条件：Wi-Fi 已联网时补发就绪事件，避免重复连接。 */
    if (wifi_manager_is_connected())
    {
        app_event_post(APP_EVT_NET_READY);
        return;
    }
    /* 前置条件：Wi-Fi 正在连接时忽略重复请求。 */
    if (wifi_manager_is_connecting())
    {
        return;
    }

    /* 第 1 步：用 Flash 里的凭据发起连接。 */
    esp_err_t err = wifi_connect_with_stored_credentials();

    /* 第 2 步：没有凭据时只记日志，启动失败时通知网络未就绪。 */
    if (err == ESP_ERR_NOT_FOUND)
    {
        joyinside_log_warn(TAG, "Connect: no stored SSID");
        return;
    }
    if (err != ESP_OK)
    {
        joyinside_log_warn(TAG, "Connect: start failed: %s", esp_err_to_name(err));
        app_event_post(APP_EVT_WIFI_NOT_READY);
    }
}

/**
 * @brief 初始化 Wi-Fi 管理器并订阅联网事件。
 *
 * @param ctx 服务框架传入的订阅上下文。
 * @return ESP_OK 表示初始化成功，ESP_FAIL 表示 Wi-Fi 管理器初始化失败。
 */
static esp_err_t svc_wifi_init(void *ctx)
{
    /* Wi-Fi 管理器初始化失败时终止服务初始化。 */
    if (wifi_manager_init() != ESP_OK)
    {
        joyinside_log_err(TAG, "Init failed: wifi_manager_init error");
        return ESP_FAIL;
    }

    wifi_manager_set_event_cb(on_wifi_event, NULL);
    app_event_subscribe(APP_EVT_WIFI_CONNECT_START, on_connect_start, ctx);
    app_event_subscribe(APP_EVT_IOT_CLOUD_CONNECTED, on_iot_cloud_connected, ctx);
    joyinside_log_info(TAG, "Init 'svc_wifi': wifi manager up");
    return ESP_OK;
}

/**
 * @brief 获取用于注册的 Wi-Fi 服务描述符。
 *
 * @return Wi-Fi 服务描述符的只读地址。
 */
const app_service_t *svc_wifi_service(void)
{
    return &s_service;
}
