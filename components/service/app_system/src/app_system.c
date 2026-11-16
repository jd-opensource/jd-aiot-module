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

/* ========================== app_system 框架卡 ==========================
 * 职责：系统主状态机——按事件推进状态，决定什么时候连云端，处理重启、深睡与恢复出厂。
 *
 *   来源（入口 3）            关键链路（本模块）                      去向（出口 7）
 * ① 事件总线 16 项 ─┬─► on_net_ready ─[未同步]─► sys_arm_ntp_gate ──► esp_timer
 *                   ├─► on_ntp_synced ─► release_cloud_connect ────► 事件总线
 *                   ├─► on_*_cloud_* ─► sys_cloud_lift/lower ─────► 事件总线
 *                   ├─► on_wifi_* / on_ble_start ─► sys_set_state ─► 事件总线
 *                   ├─► on_net_ready ─► sys_play_first_boot_prompt ► US673 提示音
 *                   ├─► on_factory_reset ─┬─► sys_clear_provisioning ► Flash 设置
 *                   │                     ├─► drv_at_uart_flush_tx ─► 串口
 *                   │                     └─► esp_restart ──────────► 复位
 *                   └─► on_sleep ─► drv_us673_power_off ─► 深睡 ──► 休眠
 * ② NTP 超时定时器 ─► on_ntp_gate_timeout ─► release_cloud_connect ► 事件总线
 * ③ 服务 init/start ─► app_system_start ─► 事件总线（设备信息检查）
 *
 * [未同步] ntp_synced 为 false；16 项订阅见 app_system_subscribe_events
 * 时序：NET_READY →[时间已同步]→ 云连接事件 → 云上线 → 状态升到 CLOUD_CONNECTED
 * ====================================================================== */

#define FACTORY_RESET_PROMPT_WAIT_MS   12000 /* 提示完成为正常路径，超时仅作故障兜底 */

/* IO2 由 RTC 上拉保持高电平，按键拉低后通过 EXT1 唤醒并复位启动。 */
#define SLEEP_WAKE_GPIO                GPIO_NUM_2

/* 等 NTP 校准系统时间后再连接云端，等不到就超时继续。 */
#define NTP_GATE_TIMEOUT_MS            15000

/* 系统状态机运行上下文。 */
typedef struct
{
    app_sys_state_t state;             /* 当前系统状态 */
    bool first_boot;                   /* 标记配网后的首次联网提示 */
    bool ntp_gate_on;                  /* NTP 等待窗口是否还开着 */
    bool ai_cloud_up;                  /* AI 云链路是否在线 */
    bool iot_cloud_up;                 /* 控制云链路是否在线 */
    esp_timer_handle_t ntp_gate_timer; /* NTP 同步超时定时器 */
    void (*reset_notify)(void);        /* 恢复出厂前通知对端复位 */
    void (*reset_teardown)(void);      /* 恢复出厂前停止云端和有声书业务 */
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

/* 系统服务的 init 与 start 回调，供 s_service 引用。 */
static esp_err_t app_system_init(void *ctx);
static esp_err_t app_system_start(void *ctx);

/* 系统服务的回调与运行上下文。 */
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
 * @brief 关闭本轮 NTP 等待窗口。
 *
 * @param[in,out] c 系统状态机上下文。
 *
 * @return 无。
 */
static void sys_cancel_ntp_gate(app_system_ctx_t *c)
{
    c->ntp_gate_on = false;

    /* NTP 等待超时定时器已创建时，停止当前计时。 */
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
 * @brief 每轮网络就绪只发出一次云连接请求。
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
    /* NTP 等待窗口没开时，不重复发布云连接事件。 */
    if (!c->ntp_gate_on)
    {
        return;
    }

    c->ntp_gate_on = false;

    /* NTP 等待超时定时器已创建时，停止当前计时。 */
    if (c->ntp_gate_timer)
    {
        esp_timer_stop(c->ntp_gate_timer);
    }

    joyinside_log_info(TAG, "NTP gate: releasing cloud connect");
    app_event_post(APP_EVT_CLOUD_CONNECT);
}

/**
 * @brief NTP 等待超时后不再阻塞，直接允许云连接。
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

/* 状态是否已经到了网络就绪或更靠后的阶段。 */
static bool sys_state_at_least_net_ready(const app_system_ctx_t *c)
{
    return c->state == APP_SYS_WIFI_READY || c->state == APP_SYS_CLOUD_NOT_CONNECTED ||
           c->state == APP_SYS_CLOUD_CONNECTED;
}

/* 本轮是 BLE 配网后的首次联网时，播一次联网成功提示音。 */
static void sys_play_first_boot_prompt(app_system_ctx_t *c)
{
    /* 前置条件：不是配网后的首次联网时，不播提示音。 */
    if (!c->first_boot)
    {
        return;
    }
    (void)drv_us673_play_prompt("net_connect_success.mp3");
    c->first_boot = false;
}

/* 是否有任意一路云链路已经在线。 */
static bool sys_cloud_any_up(const app_system_ctx_t *c)
{
    return c->ai_cloud_up || c->iot_cloud_up;
}

/* 开启 NTP 等待窗口；定时器起不来就立刻允许云连接。 */
static void sys_arm_ntp_gate(app_system_ctx_t *c)
{
    c->ntp_gate_on = true;

    /* 第 1 步：定时器可用且启动成功时，交给超时回调去允许云连接。 */
    if (c->ntp_gate_timer != NULL &&
        esp_timer_start_once(c->ntp_gate_timer, NTP_GATE_TIMEOUT_MS * 1000) == ESP_OK)
    {
        return;
    }

    /* 第 2 步：没有定时器或启动失败时，立刻允许云连接。 */
    joyinside_log_warn(TAG, "NTP gate: failed to arm timeout, releasing now");
    release_cloud_connect(c);
}

/**
 * @brief 处理网络就绪事件并开始等 NTP 同步。
 *
 * @param[in] evt 网络就绪事件，本回调不读取其载荷。
 * @param[in,out] ctx 系统状态机上下文。
 *
 * @return 无。
 */
static void on_net_ready(const app_event_t *evt, void *ctx)
{
    (void)evt;
    app_system_ctx_t *c = (app_system_ctx_t *)ctx; /* 系统状态机上下文 */

    joyinside_log_info(TAG, "Net ready: IP acquired");

    /* 前置条件：已经处于网络就绪或更靠后的状态时，忽略重复的就绪事件。 */
    if (sys_state_at_least_net_ready(c))
    {
        return;
    }

    /* 第 1 步：记 Wi-Fi 就绪，配网后的首次联网再补一声提示音。 */
    sys_set_state(c, APP_SYS_WIFI_READY);
    sys_play_first_boot_prompt(c);

    /* 第 2 步：云链路已经在线时，直接提升为云已连接。 */
    if (sys_cloud_any_up(c))
    {
        sys_set_state(c, APP_SYS_CLOUD_CONNECTED);
        return;
    }

    /* 第 3 步：系统时间已经有效（NTP、BLE 校时或 AT 校时任一来源）时，立刻允许云连接。 */
    if (joyinside_time_is_valid())
    {
        joyinside_log_info(TAG, "NTP gate: already synced, releasing cloud connect");
        app_event_post(APP_EVT_CLOUD_CONNECT);
        return;
    }

    /* 第 4 步：还没同步，开一个等待窗口最多等 15 秒。 */
    sys_arm_ntp_gate(c);
}

/* 从 NTP 同步事件里取出时间戳；载荷长度不对或指针为空时返回 false。 */
static bool sys_take_sync_time(const app_event_t *evt, uint64_t *out_now)
{
    const void *payload = app_event_payload(evt); /* 事件里的时间戳载荷 */

    /* 前置条件：载荷长度不是时间戳大小，或指针为空时，事件无效。 */
    if (evt->len != sizeof(*out_now) || payload == NULL)
    {
        return false;
    }
    memcpy(out_now, payload, sizeof(*out_now));
    return true;
}

/* 等待窗口早关了、AI 云还离线、系统又停在联网之后的阶段时，需要补发一次云连接。 */
static bool sys_should_retry_ai_cloud(const app_system_ctx_t *c, bool gate_was_on)
{
    /* 前置条件：等待窗口还在，或 AI 云已经在线时，不用补发。 */
    if (gate_was_on || c->ai_cloud_up)
    {
        return false;
    }
    return sys_state_at_least_net_ready(c);
}

/**
 * @brief 校验 NTP 同步事件并允许云连接。
 *
 * @param[in] evt 携带同步时间的 NTP 完成事件。
 * @param[in,out] ctx 系统状态机上下文。
 *
 * @return 无。
 */
static void on_ntp_synced(const app_event_t *evt, void *ctx)
{
    app_system_ctx_t *c = (app_system_ctx_t *)ctx; /* 系统状态机上下文 */
    uint64_t now = 0;                              /* 事件携带的已同步时间戳 */

    /* 前置条件：事件没带合法的时间戳时，忽略这次同步。 */
    if (!sys_take_sync_time(evt, &now))
    {
        joyinside_log_warn(TAG, "NTP gate: sync event missing payload, ignoring");
        return;
    }
    /* 前置条件：系统时间仍不在有效范围时，忽略这次同步。 */
    if (!joyinside_time_is_valid())
    {
        joyinside_log_warn(TAG, "NTP gate: synced time %llu looks bogus, ignoring",
                           (unsigned long long)now);
        return;
    }

    /* 第 1 步：允许云连接。 */
    bool gate_was_on = c->ntp_gate_on; /* 同步到达前等待窗口是否还开着 */
    release_cloud_connect(c);

    /* 第 2 步：等待窗口早关了但 AI 云还离线时，补发一次云连接请求。 */
    if (sys_should_retry_ai_cloud(c, gate_was_on))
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

/* 删掉配网身份、服务端配置和业务设置，让下次启动因为没 SSID 重新进 BLE 配网。 */
static void sys_clear_provisioning(void)
{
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
    dev_info_del(KV_CONFIG_REQUEST_URL);
    dev_info_del(KV_ACCESS_POINT_URL);
    dev_info_del(KV_AI_CONFIG_STR);
    dev_info_del(KV_USER_ID);

    /* 设备令牌也要删：开机后按重新配网的账号申请，免得旧令牌签出的 JWT 被云端判为无效。 */
    dev_info_del(KV_JOYINSIDE_DEVICETOKEN);
}

/* 播恢复出厂提示音并等它播完；没入队或等超时都只记日志，不影响复位。 */
static void sys_play_reset_prompt(void)
{
    bool queued = drv_us673_play_prompt("reset.mp3"); /* 提示音有没有进播放队列 */

    /* 前置条件：提示音没进队列时，没有可等的播放。 */
    if (!queued)
    {
        return;
    }
    /* 提示音没在时限内播完时，记一条超时日志后继续复位。 */
    if (!drv_us673_wait_prompts_idle(FACTORY_RESET_PROMPT_WAIT_MS))
    {
        joyinside_log_warn(TAG, "Factory reset prompt completion timed out");
    }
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

    /* 第 1 步：先停有声书和云连接业务。 */
    if (s_sys.reset_teardown)
    {
        s_sys.reset_teardown();
    }

    /* 第 2 步：删掉配网身份和业务设置。 */
    sys_clear_provisioning();

    /* 第 3 步：播恢复出厂提示音并等它播完。 */
    sys_play_reset_prompt();

    /* 第 4 步：通知对端复位，并把串口数据刷出去。 */
    if (s_sys.reset_notify)
    {
        s_sys.reset_notify();
        drv_at_uart_flush_tx();
    }

    /* 第 5 步：提示音等待期间可能触发闹钟，重启前最后删一次闹钟表。 */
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
 * @brief 获取当前设备主状态。
 *
 * @return 当前设备主状态。
 */
app_sys_state_t app_system_get_state(void)
{
    return s_sys.state;
}

/**
 * @brief 注册恢复出厂前停止业务的回调。
 *
 * @param[in] teardown 停止业务的回调，NULL 表示清除。
 *
 * @return 无。
 */
void app_system_set_reset_teardown(void (*teardown)(void))
{
    s_sys.reset_teardown = teardown;
}

/**
 * @brief 注册恢复出厂前通知对端的回调。
 *
 * @param[in] notify 同步通知回调，NULL 表示清除。
 *
 * @return 无。
 */
void app_system_set_reset_notify(void (*notify)(void))
{
    s_sys.reset_notify = notify;
}

/* 订阅系统状态机要处理的事件；订阅顺序就是事件派发时的回调顺序。 */
static void app_system_subscribe_events(void *ctx)
{
    app_event_subscribe(APP_EVT_INFO_CHECK,             on_info_check,              ctx);
    app_event_subscribe(APP_EVT_WIFI_CONNECT_START,     on_wifi_connect_start,      ctx);
    app_event_subscribe(APP_EVT_WIFI_NOT_READY,         on_wifi_not_ready,          ctx);
    app_event_subscribe(APP_EVT_BLE_START,              on_ble_start,               ctx);
    app_event_subscribe(APP_EVT_NET_READY,              on_net_ready,               ctx);
    app_event_subscribe(APP_EVT_NTP_SYNCED,             on_ntp_synced,              ctx);
    app_event_subscribe(APP_EVT_CLOUD_CONNECT,          on_cloud_connect,           ctx);
    app_event_subscribe(APP_EVT_AI_CLOUD_CONNECTED,     on_ai_cloud_connected,      ctx);
    app_event_subscribe(APP_EVT_AI_CLOUD_DISCONNECTED,  on_ai_cloud_down,           ctx);
    app_event_subscribe(APP_EVT_AI_CLOUD_ERROR,         on_ai_cloud_down,           ctx);
    app_event_subscribe(APP_EVT_IOT_CLOUD_CONNECTED,    on_iot_cloud_connected,     ctx);
    app_event_subscribe(APP_EVT_IOT_CLOUD_DISCONNECTED, on_iot_cloud_disconnected,  ctx);
    app_event_subscribe(APP_EVT_WAKEUP,                 on_wakeup,                  ctx);
    app_event_subscribe(APP_EVT_REBOOT,                 on_reboot,                  ctx);
    app_event_subscribe(APP_EVT_FACTORY_RESET,          on_factory_reset,           ctx);
    app_event_subscribe(APP_EVT_SLEEP,                  on_sleep,                   ctx);
}

/* 建 NTP 等待窗口的超时定时器；失败时只是少了超时兜底，不影响服务启动。 */
static void app_system_create_ntp_timer(app_system_ctx_t *c)
{
    const esp_timer_create_args_t args =
    {
        .callback = on_ntp_gate_timeout,
        .arg = c,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "ntp_gate",
    };
    esp_err_t err = esp_timer_create(&args, &c->ntp_gate_timer); /* 定时器创建结果 */

    /* 定时器没建起来时，联网事件会直接允许云连接，不需要超时计时。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "Failed to create NTP gate timer: %s", esp_err_to_name(err));
        c->ntp_gate_timer = NULL;
    }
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

/**
 * @brief 初始化系统状态机及 NTP 等待超时定时器。
 *
 * @param[in,out] ctx 系统状态机上下文。
 *
 * @return 固定返回 ESP_OK；定时器创建失败不阻断服务初始化。
 */
static esp_err_t app_system_init(void *ctx)
{
    app_system_ctx_t *c = (app_system_ctx_t *)ctx; /* 系统状态机上下文 */

    app_system_subscribe_events(ctx);
    app_system_create_ntp_timer(c);

    joyinside_log_info(TAG, "Init 'app_system': state machine subscribed (NTP gate on)");
    return ESP_OK;
}

/**
 * @brief 获取系统服务描述符。
 *
 * @return 指向系统服务静态描述符的指针。
 */
const app_service_t *app_system_service(void)
{
    return &s_service;
}
