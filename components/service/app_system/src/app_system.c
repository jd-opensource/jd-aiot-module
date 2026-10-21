#include "app_system.h"
#include "app_event.h"
#include "svc_dev_info.h"
#include "drv_us673.h"
#include "drv_at_uart.h"

#include <stdint.h>
#include <string.h>

#include "esp_timer.h"

#include "joyinside_log.h"
#include "joyinside_time.h"
#include "esp_system.h"
#include "esp_sleep.h"
#include "driver/rtc_io.h"

#define FACTORY_RESET_PROMPT_WAIT_MS  12000  /* 提示完成为正常路径，超时仅作故障兜底 */

/* IO2 由 RTC 上拉保持高电平，按键拉低后通过 EXT1 唤醒并复位启动。 */
#define SLEEP_WAKE_GPIO  GPIO_NUM_2

/* 等待 NTP 校准系统时间后再连接云端，超时则兜底放行。 */
#define NTP_GATE_TIMEOUT_MS  15000

/* 系统状态机运行上下文。 */
typedef struct
{
    app_sys_state_t state;                 /* 当前系统状态 */
    bool first_boot;                       /* 标记配网后的首次联网提示 */
    bool ntp_gate_armed;                   /* NTP 云连接门禁是否已开启 */
    bool ntp_synced;                       /* 系统时间是否已同步 */
    bool ai_cloud_up;                      /* AI 云链路是否在线 */
    bool iot_cloud_up;                     /* 控制云链路是否在线 */
    esp_timer_handle_t ntp_gate_timer;     /* NTP 同步超时定时器 */
    void (*reset_notify)(void);            /* 恢复出厂前通知对端复位 */
    void (*reset_teardown)(void);          /* 恢复出厂前停止云端和有声书业务 */
} app_system_ctx_t;

/* 系统服务日志标签。 */
static const char *TAG = "app_system";
/* s_sys 保存系统状态机的唯一运行上下文。 */
static app_system_ctx_t s_sys =
{
    .state = APP_SYS_UNKNOWN,
    /* BLE 配网后置位，首次联网成功后清除。 */
    .first_boot = false,
};

/**
 * @brief 更新系统状态并发布状态变化事件。
 *
 * @param[in,out] c 系统状态机上下文。
 * @param[in] next 目标系统状态。
 *
 * @return 无。
 */
static void sys_set_state(app_system_ctx_t *c, app_sys_state_t next)
{
    /* 当前状态与目标状态不同时，更新状态并通知串口服务。 */
    if (c->state != next)
    {
        joyinside_log_info(TAG, "State: %d -> %d", (int)c->state, (int)next);
        c->state = next;
        /* state 保存用于事件载荷的单字节系统状态。 */
        uint8_t state = (uint8_t)c->state;
        app_event_post_data(APP_EVT_SYS_STATE_CHANGED, &state, sizeof(state));
    }
}

/**
 * @brief 关闭本轮 NTP 云连接门禁。
 *
 * @param[in,out] c 系统状态机上下文。
 *
 * @return 无。
 */
static void sys_cancel_ntp_gate(app_system_ctx_t *c)
{
    c->ntp_gate_armed = false;

    /* NTP 门禁定时器已创建时，停止当前超时计时。 */
    if (c->ntp_gate_timer)
    {
        esp_timer_stop(c->ntp_gate_timer);
    }
}

/**
 * @brief 检查设备身份并更新等待状态。
 *
 * @param[in] evt 设备信息检查事件，本回调不读取其载荷。
 * @param[in,out] ctx 系统状态机上下文。
 *
 * @return 无。
 */
static void on_info_check(const app_event_t *evt, void *ctx)
{
    (void)evt;
    /* c 指向系统状态机上下文。 */
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;
    /* st 保存设备身份信息检查结果。 */
    dev_info_status_t st = dev_info_check();

    /* 身份信息缺失：未配置 JoyInside 身份，或未配置小爱产品标识。 */
    if (st == DEV_INFO_NO_JOYINSIDE || st == DEV_INFO_NO_XIOT_PID)
    {
        sys_cancel_ntp_gate(c);
        sys_set_state(c, APP_SYS_WAIT_UART_INFO);
    }
}

/**
 * @brief 处理 Wi-Fi 连接开始事件。
 *
 * @param[in] evt Wi-Fi 连接开始事件，本回调不读取其载荷。
 * @param[in] ctx 系统状态机上下文。
 *
 * @return 无。
 */
static void on_wifi_connect_start(const app_event_t *evt, void *ctx)
{
    (void)evt;
    /* c 指向系统状态机上下文。 */
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;

    /* 本轮由 BLE 配网触发首次联网时，播放一次联网提示音。 */
    if (c->first_boot)
    {
        (void)drv_us673_play_prompt("wifi_connecting.mp3");
    }
}

/**
 * @brief 处理 Wi-Fi 不可用事件并回退状态。
 *
 * @param[in] evt Wi-Fi 不可用事件，本回调不读取其载荷。
 * @param[in,out] ctx 系统状态机上下文。
 *
 * @return 无。
 */
static void on_wifi_not_ready(const app_event_t *evt, void *ctx)
{
    (void)evt;
    /* c 指向系统状态机上下文。 */
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;

    sys_cancel_ntp_gate(c);
    c->ai_cloud_up = false;
    c->iot_cloud_up = false;
    sys_set_state(c, APP_SYS_CONFIGED_NOT_WIFI);
}

/**
 * @brief 处理 BLE 配网启动事件。
 *
 * @param[in] evt BLE 配网启动事件，本回调不读取其载荷。
 * @param[in,out] ctx 系统状态机上下文。
 *
 * @return 无。
 */
static void on_ble_start(const app_event_t *evt, void *ctx)
{
    (void)evt;
    /* c 指向系统状态机上下文。 */
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;

    joyinside_log_info(TAG, "BLE start: entering provisioning (not yet implemented)");
    /* 标记本轮配网，联网成功后播放一次提示音。 */
    c->first_boot = true;
    sys_set_state(c, APP_SYS_NOT_CONFIG);
}

/**
 * @brief 每轮网络就绪仅释放一次云连接门禁。
 *
 * @note 该函数可能由事件任务和定时器任务并发调用，下游事件任务会过滤重复请求；
 *       若取消过滤，需为此处加锁。
 *
 * @param[in,out] c 系统状态机上下文。
 *
 * @return 无。
 */
static void release_cloud_connect(app_system_ctx_t *c)
{
    /* NTP 门禁未开启时，不重复发布云连接事件。 */
    if (!c->ntp_gate_armed)
    {
        return;
    }

    c->ntp_gate_armed = false;

    /* NTP 门禁定时器已创建时，停止当前超时计时。 */
    if (c->ntp_gate_timer)
    {
        esp_timer_stop(c->ntp_gate_timer);
    }

    joyinside_log_info(TAG, "NTP gate: releasing cloud connect");
    app_event_post(APP_EVT_CLOUD_CONNECT);
}

/**
 * @brief NTP 等待超时后非阻塞放行云连接。
 *
 * @param[in,out] arg 系统状态机上下文。
 *
 * @return 无。
 */
static void on_ntp_gate_timeout(void *arg)
{
    /* c 指向系统状态机上下文。 */
    app_system_ctx_t *c = (app_system_ctx_t *)arg;

    joyinside_log_warn(TAG, "NTP gate: sync timeout, releasing cloud connect (best-effort)");
    release_cloud_connect(c);
}

/**
 * @brief 处理网络就绪事件并开启云连接门禁。
 *
 * @param[in] evt 网络就绪事件，本回调不读取其载荷。
 * @param[in,out] ctx 系统状态机上下文。
 *
 * @return 无。
 */
static void on_net_ready(const app_event_t *evt, void *ctx)
{
    (void)evt;
    /* c 指向系统状态机上下文。 */
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;

    joyinside_log_info(TAG, "Net ready: IP acquired");

    /* 当前已处于 Wi-Fi 就绪、等待云连接或云已连接状态时，忽略重复网络就绪事件。 */
    if (c->state == APP_SYS_WIFI_READY ||
        c->state == APP_SYS_CLOUD_NOT_CONNECTED ||
        c->state == APP_SYS_CLOUD_CONNECTED)
    {
        return;
    }

    sys_set_state(c, APP_SYS_WIFI_READY);

    /* 本轮由 BLE 配网触发首次联网时，播放一次联网成功提示音。 */
    if (c->first_boot)
    {
        (void)drv_us673_play_prompt("net_connect_success.mp3");
        c->first_boot = false;
    }

    /* AI 云链路或控制云链路已在线时，直接提升为云已连接状态。 */
    if (c->ai_cloud_up || c->iot_cloud_up)
    {
        sys_set_state(c, APP_SYS_CLOUD_CONNECTED);
        return;
    }

    /* 系统时间已经同步时，无需启动 NTP 等待定时器。 */
    if (c->ntp_synced)
    {
        joyinside_log_info(TAG, "NTP gate: already synced, releasing cloud connect");
        app_event_post(APP_EVT_CLOUD_CONNECT);
        return;
    }

    c->ntp_gate_armed = true;

    /* 无可用定时器，或 NTP 门禁超时定时器启动失败时，立即放行云连接。 */
    if (c->ntp_gate_timer == NULL ||
        esp_timer_start_once(c->ntp_gate_timer, NTP_GATE_TIMEOUT_MS * 1000) != ESP_OK)
    {
        joyinside_log_warn(TAG, "NTP gate: failed to arm timeout, releasing now");
        release_cloud_connect(c);
    }
}

/**
 * @brief 校验 NTP 同步事件并释放云连接门禁。
 *
 * @param[in] evt 携带同步时间的 NTP 完成事件。
 * @param[in,out] ctx 系统状态机上下文。
 *
 * @return 无。
 */
static void on_ntp_synced(const app_event_t *evt, void *ctx)
{
    /* c 指向系统状态机上下文。 */
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;
    /* now 保存事件携带的已同步时间戳。 */
    uint64_t now = 0;
    /* payload 指向 NTP 同步事件载荷。 */
    const void *payload = app_event_payload(evt);

    /* 同步事件无效：载荷长度不匹配时间戳大小，或载荷指针为空。 */
    if (evt->len != sizeof(now) || payload == NULL)
    {
        joyinside_log_warn(TAG, "NTP gate: sync event missing payload, ignoring");
        return;
    }

    memcpy(&now, payload, sizeof(now));

    /* 当前系统时间未达到有效范围时，忽略本次同步事件。 */
    if (!joyinside_time_is_valid())
    {
        joyinside_log_warn(TAG, "NTP gate: synced time %llu looks bogus, ignoring",
                           (unsigned long long)now);
        return;
    }

    /* gate_was_armed 记录同步事件到达前门禁是否仍在等待。 */
    bool gate_was_armed = c->ntp_gate_armed;
    c->ntp_synced = true;
    release_cloud_connect(c);

    /* 门禁已提前释放、AI 云仍离线，且系统处于 Wi-Fi 就绪、等待云连接或云已连接状态时，重试 AI 云连接。 */
    if (!gate_was_armed &&
        !c->ai_cloud_up &&
        (c->state == APP_SYS_WIFI_READY ||
         c->state == APP_SYS_CLOUD_NOT_CONNECTED ||
         c->state == APP_SYS_CLOUD_CONNECTED))
    {
        joyinside_log_info(TAG, "Late time sync: reconnecting AI cloud");
        app_event_post(APP_EVT_CLOUD_CONNECT);
    }
}

/**
 * @brief 处理云连接请求并更新等待状态。
 *
 * @param[in] evt 云连接请求事件，本回调不读取其载荷。
 * @param[in,out] ctx 系统状态机上下文。
 *
 * @return 无。
 */
static void on_cloud_connect(const app_event_t *evt, void *ctx)
{
    (void)evt;
    /* c 指向系统状态机上下文。 */
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;

    joyinside_log_info(TAG, "Cloud connect: requested");

    /* AI 云与控制云均离线，且系统处于 Wi-Fi 就绪或等待云连接状态时，标记云未连接。 */
    if (!c->ai_cloud_up &&
        !c->iot_cloud_up &&
        (c->state == APP_SYS_WIFI_READY || c->state == APP_SYS_CLOUD_NOT_CONNECTED))
    {
        sys_set_state(c, APP_SYS_CLOUD_NOT_CONNECTED);
    }
}

/**
 * @brief 记录语音唤醒事件。
 *
 * @param[in] evt 语音唤醒事件，本回调不读取其载荷。
 * @param[in] ctx 事件订阅上下文，本回调未使用。
 *
 * @return 无。
 */
static void on_wakeup(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;
    joyinside_log_info(TAG, "Wakeup: US673 wake word");
}

/**
 * @brief 云链路上线时提升已有网络连接的系统状态。
 *
 * @param[in,out] c 系统状态机上下文。
 *
 * @return 无。
 */
static void sys_cloud_lift(app_system_ctx_t *c)
{
    /* 系统处于 Wi-Fi 就绪或等待云连接状态时，提升为云已连接。 */
    if (c->state == APP_SYS_WIFI_READY || c->state == APP_SYS_CLOUD_NOT_CONNECTED)
    {
        sys_set_state(c, APP_SYS_CLOUD_CONNECTED);
    }
}

/**
 * @brief 两路云均离线时回退系统状态。
 *
 * @param[in,out] c 系统状态机上下文。
 *
 * @return 无。
 */
static void sys_cloud_lower(app_system_ctx_t *c)
{
    /* AI 云与控制云均离线，且系统原为云已连接时，回退为云未连接。 */
    if (!c->ai_cloud_up &&
        !c->iot_cloud_up &&
        c->state == APP_SYS_CLOUD_CONNECTED)
    {
        sys_set_state(c, APP_SYS_CLOUD_NOT_CONNECTED);
    }
}

/**
 * @brief 记录 AI 云上线并提升系统状态。
 *
 * @param[in] evt AI 云上线事件，本回调不读取其载荷。
 * @param[in,out] ctx 系统状态机上下文。
 *
 * @return 无。
 */
static void on_ai_cloud_connected(const app_event_t *evt, void *ctx)
{
    (void)evt;
    /* c 指向系统状态机上下文。 */
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;

    /* Wi-Fi 尚未就绪或系统尚未初始化时，忽略迟到的 AI 云上线事件。 */
    if (c->state == APP_SYS_CONFIGED_NOT_WIFI || c->state == APP_SYS_UNKNOWN)
    {
        return;
    }

    c->ai_cloud_up = true;
    sys_cloud_lift(c);
}

/**
 * @brief 记录 AI 云离线并回退系统状态。
 *
 * @param[in] evt AI 云离线事件，本回调不读取其载荷。
 * @param[in,out] ctx 系统状态机上下文。
 *
 * @return 无。
 */
static void on_ai_cloud_down(const app_event_t *evt, void *ctx)
{
    (void)evt;
    /* c 指向系统状态机上下文。 */
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;

    c->ai_cloud_up = false;
    sys_cloud_lower(c);
}

/**
 * @brief 记录控制云上线并提升系统状态。
 *
 * @param[in] evt 控制云上线事件，本回调不读取其载荷。
 * @param[in,out] ctx 系统状态机上下文。
 *
 * @return 无。
 */
static void on_iot_cloud_connected(const app_event_t *evt, void *ctx)
{
    (void)evt;
    /* c 指向系统状态机上下文。 */
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;

    /* Wi-Fi 尚未就绪或系统尚未初始化时，忽略迟到的控制云上线事件。 */
    if (c->state == APP_SYS_CONFIGED_NOT_WIFI || c->state == APP_SYS_UNKNOWN)
    {
        return;
    }

    c->iot_cloud_up = true;
    sys_cloud_lift(c);
}

/**
 * @brief 记录控制云离线并回退系统状态。
 *
 * @param[in] evt 控制云离线事件，本回调不读取其载荷。
 * @param[in,out] ctx 系统状态机上下文。
 *
 * @return 无。
 */
static void on_iot_cloud_disconnected(const app_event_t *evt, void *ctx)
{
    (void)evt;
    /* c 指向系统状态机上下文。 */
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;

    c->iot_cloud_up = false;
    sys_cloud_lower(c);
}

/**
 * @brief 处理系统重启事件。
 *
 * @param[in] evt 系统重启事件，本回调不读取其载荷。
 * @param[in] ctx 事件订阅上下文，本回调未使用。
 *
 * @return 无，芯片复位后不再返回。
 */
static void on_reboot(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;
    joyinside_log_warn(TAG, "Reboot: restarting");
    esp_restart();
}

/**
 * @brief 清除配网身份并执行恢复出厂重启。
 *
 * @param[in] evt 恢复出厂事件，本回调不读取其载荷。
 * @param[in] ctx 事件订阅上下文，本回调未使用。
 *
 * @return 无，芯片复位后不再返回。
 */
static void on_factory_reset(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;

    joyinside_log_warn(TAG, "Factory reset: clearing provisioning and restarting");

    /* 已注册业务收尾回调时，先停止有声书和云连接。 */
    if (s_sys.reset_teardown)
    {
        s_sys.reset_teardown();
    }

    /* 删除配网身份，使下次启动因无 SSID 重新进入 BLE 配网。 */
    dev_info_del(KV_SSID);
    dev_info_del(KV_PSK);
    dev_info_del(KV_JOYINSIDE_BOTID);
    dev_info_del(KV_DEV_VOL);
    dev_info_del(KV_AUDIO_ENABLE);
    dev_info_del(KV_MIC_ENABLE);
    dev_info_del(KV_SPEAKER_ENABLE);
    dev_info_del(KV_FULL_DUPLEX);
    dev_info_del(KV_DIALOGUE_SILENCE_SECONDS);
    dev_info_del(KV_VOICE_WAKEUP);
    dev_info_del(KV_NEARBY_WAKEUP);
    dev_info_del(KV_TIMER_CONFIG);
    /* 删除设备令牌，使开机后按重新配网的账号重新申请，避免旧令牌签出的 JWT 被云端判为无效。 */
    dev_info_del(KV_JOYINSIDE_DEVICETOKEN);

    /* reset_prompt_queued 表示恢复出厂提示音是否成功进入播放队列。 */
    bool reset_prompt_queued = drv_us673_play_prompt("reset.mp3");

    /* 提示音已入队但未在等待时限内播放完成时，记录超时后继续复位。 */
    if (reset_prompt_queued &&
        !drv_us673_wait_prompts_idle(FACTORY_RESET_PROMPT_WAIT_MS))
    {
        joyinside_log_warn(TAG, "Factory reset prompt completion timed out");
    }

    /* 已注册对端通知回调时，在提示音终态后通知对端并刷出串口数据。 */
    if (s_sys.reset_notify)
    {
        s_sys.reset_notify();
        drv_at_uart_flush_tx();
    }

    /* 提示音等待期间可能触发闹钟，重启前最后删除闹钟表以防状态被重新写回。 */
    dev_info_del(KV_ALARM_CONFIG);
    esp_restart();
}

/**
 * @brief 关闭协处理器并进入深度睡眠。
 *
 * @param[in] evt 深度睡眠事件，本回调不读取其载荷。
 * @param[in] ctx 事件订阅上下文，本回调未使用。
 *
 * @return 无，进入深度睡眠后不再返回。
 */
static void on_sleep(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;

    joyinside_log_warn(TAG, "Sleep: entering deep sleep, wake by IO%d tap", SLEEP_WAKE_GPIO);
    drv_at_uart_flush_tx();
    /* 关闭 US673，唤醒复位后由初始化流程重新上电。 */
    drv_us673_power_off();
    /* 配置 IO2 低电平唤醒，并保持 RTC 上拉避免误唤醒。 */
    esp_sleep_enable_ext1_wakeup_io(1ULL << SLEEP_WAKE_GPIO, ESP_EXT1_WAKEUP_ANY_LOW);
    rtc_gpio_pullup_en(SLEEP_WAKE_GPIO);
    rtc_gpio_pulldown_dis(SLEEP_WAKE_GPIO);
    esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);
    esp_deep_sleep_start();  /* 进入后不返回 */
}

/**
 * @brief 初始化系统状态机及 NTP 门禁定时器。
 *
 * @param[in,out] ctx 系统状态机上下文。
 *
 * @return 固定返回 ESP_OK；定时器创建失败不阻断服务初始化。
 */
static esp_err_t app_system_init(void *ctx)
{
    /* 订阅系统状态机处理的全部应用事件。 */
    app_event_subscribe(APP_EVT_INFO_CHECK,                on_info_check,             ctx);  /* 检查设备信息 */
    app_event_subscribe(APP_EVT_WIFI_CONNECT_START,        on_wifi_connect_start,     ctx);  /* 开始连接 Wi-Fi */
    app_event_subscribe(APP_EVT_WIFI_NOT_READY,            on_wifi_not_ready,         ctx);  /* Wi-Fi 不可用 */
    app_event_subscribe(APP_EVT_BLE_START,                 on_ble_start,              ctx);  /* 启动 BLE 配网 */
    app_event_subscribe(APP_EVT_NET_READY,                 on_net_ready,              ctx);  /* 网络获取 IP */
    app_event_subscribe(APP_EVT_NTP_SYNCED,                on_ntp_synced,             ctx);  /* 系统时间同步完成 */
    app_event_subscribe(APP_EVT_CLOUD_CONNECT,             on_cloud_connect,          ctx);  /* 请求连接云服务 */
    app_event_subscribe(APP_EVT_AI_CLOUD_CONNECTED,        on_ai_cloud_connected,     ctx);  /* AI 云连接成功 */
    app_event_subscribe(APP_EVT_AI_CLOUD_DISCONNECTED,     on_ai_cloud_down,          ctx);  /* AI 云连接断开 */
    app_event_subscribe(APP_EVT_AI_CLOUD_ERROR,            on_ai_cloud_down,          ctx);  /* AI 云连接异常 */
    app_event_subscribe(APP_EVT_IOT_CLOUD_CONNECTED,       on_iot_cloud_connected,    ctx);  /* IoT 云连接成功 */
    app_event_subscribe(APP_EVT_IOT_CLOUD_DISCONNECTED,    on_iot_cloud_disconnected, ctx);  /* IoT 云连接断开 */
    app_event_subscribe(APP_EVT_WAKEUP,                    on_wakeup,                 ctx);  /* 语音唤醒 */
    app_event_subscribe(APP_EVT_REBOOT,                    on_reboot,                 ctx);  /* 系统重启 */
    app_event_subscribe(APP_EVT_FACTORY_RESET,             on_factory_reset,          ctx);  /* 恢复出厂设置 */
    app_event_subscribe(APP_EVT_SLEEP,                     on_sleep,                  ctx);  /* 进入深度睡眠 */

    /* c 指向系统状态机上下文。 */
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;
    /* args 描述 NTP 门禁超时定时器的回调和调度方式。 */
    const esp_timer_create_args_t args =
    {
        .callback = on_ntp_gate_timeout,
        .arg = c,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "ntp_gate",
    };
    /* err 保存 NTP 门禁定时器的创建结果。 */
    esp_err_t err = esp_timer_create(&args, &c->ntp_gate_timer);

    /* 定时器创建失败时禁用超时计时，由联网事件直接放行。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "Failed to create NTP gate timer: %s", esp_err_to_name(err));
        c->ntp_gate_timer = NULL;
    }

    joyinside_log_info(TAG, "Init 'app_system': state machine subscribed (NTP gate on)");
    return ESP_OK;
}

/**
 * @brief 启动系统状态机的设备信息检查。
 *
 * @param[in] ctx 服务上下文，本函数未使用。
 *
 * @return 设备信息检查事件的投递结果。
 */
static esp_err_t app_system_start(void *ctx)
{
    (void)ctx;
    return app_event_post(APP_EVT_INFO_CHECK);
}

/* s_service 描述系统服务的生命周期入口和运行上下文。 */
static const app_service_t s_service =
{
    .name = "app_system",
    .init = app_system_init,
    .start = app_system_start,
    .stop = NULL,
    .deinit = NULL,
    .ctx = &s_sys,
};

/**
 * @brief 获取系统服务生命周期描述符。
 *
 * @return 指向系统服务静态描述符的指针。
 */
const app_service_t *app_system_service(void)
{
    return &s_service;
}

/**
 * @brief 获取当前设备主状态。
 *
 * @return 当前设备主状态。
 */
app_sys_state_t app_system_get_state(void)
{
    return s_sys.state;
}

/**
 * @brief 注册恢复出厂前的业务收尾回调。
 *
 * @param[in] teardown 收尾回调，NULL 表示清除。
 *
 * @return 无。
 */
void app_system_set_reset_teardown(void (*teardown)(void))
{
    s_sys.reset_teardown = teardown;
}

/**
 * @brief 注册恢复出厂前的对端通知回调。
 *
 * @param[in] notify 同步通知回调，NULL 表示清除。
 *
 * @return 无。
 */
void app_system_set_reset_notify(void (*notify)(void))
{
    s_sys.reset_notify = notify;
}
