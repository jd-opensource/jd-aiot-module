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

typedef struct {
    app_sys_state_t state;                 /* 当前系统状态 */
    bool            first_boot;            /* 标记配网后的首次联网提示 */
    bool            ntp_gate_armed;        /* NTP 云连接门禁是否已开启 */
    bool            ntp_synced;            /* 系统时间是否已同步 */
    bool            ai_cloud_up;           /* AI 云链路是否在线 */
    bool            iot_cloud_up;          /* 控制云链路是否在线 */
    esp_timer_handle_t ntp_gate_timer;      /* NTP 同步超时定时器 */
    void           (*reset_notify)(void);   /* 恢复出厂前通知对端复位 */
    void           (*reset_teardown)(void); /* 恢复出厂前停止云端和有声书业务 */
} app_system_ctx_t;

static const char *TAG = "app_system";
static app_system_ctx_t s_sys = {
    .state = APP_SYS_UNKNOWN,
    /* BLE 配网后置位，首次联网成功后清除。 */
    .first_boot = false,
};

/* 更新系统状态并发布状态变化事件。 */
static void sys_set_state(app_system_ctx_t *c, app_sys_state_t next)
{
    /* 状态变化时同步通知串口服务。 */
    if (c->state != next) {
        joyinside_log_info(TAG, "State: %d -> %d", (int)c->state, (int)next);
        c->state = next;
        uint8_t state = (uint8_t)c->state;
        app_event_post_data(APP_EVT_SYS_STATE_CHANGED, &state, sizeof(state));
    }
}

/* 关闭本轮 NTP 云连接门禁。 */
static void sys_cancel_ntp_gate(app_system_ctx_t *c)
{
    c->ntp_gate_armed = false;
    if (c->ntp_gate_timer) {
        esp_timer_stop(c->ntp_gate_timer);
    }
}

/* 检查设备身份并更新等待状态。 */
static void on_info_check(const app_event_t *evt, void *ctx)
{
    /* 身份缺失时进入等待串口信息状态。 */
    (void)evt;
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;
    dev_info_status_t st = dev_info_check();
    if (st == DEV_INFO_NO_JOYINSIDE || st == DEV_INFO_NO_XIOT_PID) {
        sys_cancel_ntp_gate(c);
        sys_set_state(c, APP_SYS_WAIT_UART_INFO);
    }
}

/* 处理 Wi-Fi 连接开始事件。 */
static void on_wifi_connect_start(const app_event_t *evt, void *ctx)
{
    (void)evt;
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;
    /* 仅在本轮 BLE 配网后播放一次联网提示音。 */
    if (c->first_boot) {
        (void)drv_us673_play_prompt("wifi_connecting.mp3");
    }
}

/* 处理 Wi-Fi 不可用事件并回退状态。 */
static void on_wifi_not_ready(const app_event_t *evt, void *ctx)
{
    /* 真实网络不可用时回到等待 Wi-Fi 状态。 */
    (void)evt;
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;
    sys_cancel_ntp_gate(c);
    c->ai_cloud_up = false;
    c->iot_cloud_up = false;
    sys_set_state(c, APP_SYS_CONFIGED_NOT_WIFI);
}

/* 处理 BLE 配网启动事件。 */
static void on_ble_start(const app_event_t *evt, void *ctx)
{
    (void)evt;
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;
    joyinside_log_info(TAG, "BLE start: entering provisioning (not yet implemented)");
    /* 标记本轮配网，联网成功后播放一次提示音。 */
    c->first_boot = true;
    sys_set_state(c, APP_SYS_NOT_CONFIG);
}

/* 每轮网络就绪仅释放一次云连接门禁。该函数可能由事件任务和定时器任务并发调用，
   下游事件任务会过滤重复请求；若取消过滤，需为此处加锁。 */
static void release_cloud_connect(app_system_ctx_t *c)
{
    /* 每轮网络就绪只释放一次云连接门禁。 */
    if (!c->ntp_gate_armed) {
        return;
    }
    c->ntp_gate_armed = false;
    if (c->ntp_gate_timer) {
        esp_timer_stop(c->ntp_gate_timer);
    }
    joyinside_log_info(TAG, "NTP gate: releasing cloud connect");
    app_event_post(APP_EVT_CLOUD_CONNECT);
}

/* 定时器任务仅负责非阻塞放行，避免 NTP 失效时云连接永久等待。 */
static void on_ntp_gate_timeout(void *arg)
{
    /* NTP 超时后放行云连接，避免设备一直等待。 */
    app_system_ctx_t *c = (app_system_ctx_t *)arg;
    joyinside_log_warn(TAG, "NTP gate: sync timeout, releasing cloud connect (best-effort)");
    release_cloud_connect(c);
}

/* 处理网络就绪事件并开启云连接门禁。 */
static void on_net_ready(const app_event_t *evt, void *ctx)
{
    (void)evt;
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;
    joyinside_log_info(TAG, "Net ready: IP acquired");
    if (c->state == APP_SYS_WIFI_READY ||
        c->state == APP_SYS_CLOUD_NOT_CONNECTED ||
        c->state == APP_SYS_CLOUD_CONNECTED) {
        return;
    }
    sys_set_state(c, APP_SYS_WIFI_READY);
    /* 配网后的首次联网成功只播放一次提示音。 */
    if (c->first_boot) {
        (void)drv_us673_play_prompt("net_connect_success.mp3");
        c->first_boot = false;
    }
    if (c->ai_cloud_up || c->iot_cloud_up) {
        sys_set_state(c, APP_SYS_CLOUD_CONNECTED);
        return;
    }
    /* 等待 NTP 同步后连接云端，超时则由定时器兜底放行。 */
    if (c->ntp_synced) {
        joyinside_log_info(TAG, "NTP gate: already synced, releasing cloud connect");
        app_event_post(APP_EVT_CLOUD_CONNECT);
        return;
    }
    c->ntp_gate_armed = true;
    if (c->ntp_gate_timer == NULL ||
        esp_timer_start_once(c->ntp_gate_timer, NTP_GATE_TIMEOUT_MS * 1000) != ESP_OK) {
        joyinside_log_warn(TAG, "NTP gate: failed to arm timeout, releasing now");
        release_cloud_connect(c);
    }
}

/* 校验 NTP 同步事件并释放云连接门禁。 */
static void on_ntp_synced(const app_event_t *evt, void *ctx)
{
    /* 校验同步时间后释放云连接门禁。 */
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;
    uint64_t now = 0;
    const void *payload = app_event_payload(evt);
    if (evt->len != sizeof(now) || payload == NULL) {
        joyinside_log_warn(TAG, "NTP gate: sync event missing payload, ignoring");
        return;
    }
    memcpy(&now, payload, sizeof(now));
    if (!joyinside_time_is_valid()) {
        joyinside_log_warn(TAG, "NTP gate: synced time %llu looks bogus, ignoring",
                           (unsigned long long)now);
        return;
    }
    bool gate_was_armed = c->ntp_gate_armed;
    c->ntp_synced = true;
    release_cloud_connect(c);
    /* 门禁已提前释放且网络有效时，重新触发尚未建立的 AI 云连接。 */
    if (!gate_was_armed && !c->ai_cloud_up &&
        (c->state == APP_SYS_WIFI_READY ||
         c->state == APP_SYS_CLOUD_NOT_CONNECTED ||
         c->state == APP_SYS_CLOUD_CONNECTED)) {
        joyinside_log_info(TAG, "Late time sync: reconnecting AI cloud");
        app_event_post(APP_EVT_CLOUD_CONNECT);
    }
}

/* 处理云连接请求并更新等待状态。 */
static void on_cloud_connect(const app_event_t *evt, void *ctx)
{
    /* 两路云均离线时进入云未连接状态。 */
    (void)evt;
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;
    joyinside_log_info(TAG, "Cloud connect: requested");
    if (!c->ai_cloud_up && !c->iot_cloud_up &&
        (c->state == APP_SYS_WIFI_READY || c->state == APP_SYS_CLOUD_NOT_CONNECTED)) {
        sys_set_state(c, APP_SYS_CLOUD_NOT_CONNECTED);
    }
}

/* 记录语音唤醒事件。 */
static void on_wakeup(const app_event_t *evt, void *ctx)
{
    /* 记录 US673 唤醒事件，后续阶段接入对话流程。 */
    (void)evt;
    (void)ctx;
    joyinside_log_info(TAG, "Wakeup: US673 wake word");
}

/* 云链路上线时仅提升已有网络连接的状态，忽略迟到的云事件。 */
static void sys_cloud_lift(app_system_ctx_t *c)
{
    /* 仅在网络已就绪时提升为云连接状态。 */
    if (c->state == APP_SYS_WIFI_READY || c->state == APP_SYS_CLOUD_NOT_CONNECTED) {
        sys_set_state(c, APP_SYS_CLOUD_CONNECTED);
    }
}

/* 两路云均离线时才回退状态，避免一路断开覆盖另一路在线状态。 */
static void sys_cloud_lower(app_system_ctx_t *c)
{
    /* Wi-Fi 有效且两路云均离线时进入状态 4。 */
    if (!c->ai_cloud_up && !c->iot_cloud_up && c->state == APP_SYS_CLOUD_CONNECTED) {
        sys_set_state(c, APP_SYS_CLOUD_NOT_CONNECTED);
    }
}

/* 记录 AI 云上线并提升系统状态。 */
static void on_ai_cloud_connected(const app_event_t *evt, void *ctx)
{
    /* 无 Wi-Fi 时忽略迟到事件，等待配置时仅保留连接事实。 */
    (void)evt;
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;
    if (c->state == APP_SYS_CONFIGED_NOT_WIFI || c->state == APP_SYS_UNKNOWN) {
        return;
    }
    c->ai_cloud_up = true;
    sys_cloud_lift(c);
}

/* 记录 AI 云离线并回退系统状态。 */
static void on_ai_cloud_down(const app_event_t *evt, void *ctx)
{
    /* 记录 AI 云离线并重新评估系统状态。 */
    (void)evt;
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;
    c->ai_cloud_up = false;
    sys_cloud_lower(c);
}

/* 记录控制云上线并提升系统状态。 */
static void on_iot_cloud_connected(const app_event_t *evt, void *ctx)
{
    /* 无 Wi-Fi 时忽略迟到事件，等待配置时仅保留连接事实。 */
    (void)evt;
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;
    if (c->state == APP_SYS_CONFIGED_NOT_WIFI || c->state == APP_SYS_UNKNOWN) {
        return;
    }
    c->iot_cloud_up = true;
    sys_cloud_lift(c);
}

/* 记录控制云离线并回退系统状态。 */
static void on_iot_cloud_disconnected(const app_event_t *evt, void *ctx)
{
    /* 记录控制云离线并重新评估系统状态。 */
    (void)evt;
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;
    c->iot_cloud_up = false;
    sys_cloud_lower(c);
}

/* 处理系统重启事件。 */
static void on_reboot(const app_event_t *evt, void *ctx)
{
    /* 收到重启事件后立即复位芯片。 */
    (void)evt;
    (void)ctx;
    joyinside_log_warn(TAG, "Reboot: restarting");
    esp_restart();
}

/* 清除配网身份并执行恢复出厂重启。 */
static void on_factory_reset(const app_event_t *evt, void *ctx)
{
    /* 清除设备身份并在提示完成后重启。 */
    (void)evt;
    (void)ctx;
    joyinside_log_warn(TAG, "Factory reset: clearing provisioning and restarting");
    /* 先停止有声书和云连接，避免占用提示音通道和复位等待时间。 */
    if (s_sys.reset_teardown) {
        s_sys.reset_teardown();
    }
    /* 删除配网身份，使下次启动因无 SSID 重新进入 BLE 配网。 */
    dev_info_del(KV_SSID);
    dev_info_del(KV_PSK);
    dev_info_del(KV_JOYINSIDE_BOTID);
    dev_info_del(KV_DEV_VOL);
    dev_info_del(KV_TIMER_CONFIG);
    bool reset_prompt_queued = drv_us673_play_prompt("reset.mp3");
    if (reset_prompt_queued &&
        !drv_us673_wait_prompts_idle(FACTORY_RESET_PROMPT_WAIT_MS)) {
        joyinside_log_warn(TAG, "Factory reset prompt completion timed out");
    }
    /* 提示音达到终态后再通知对端复位，避免 US673 提前重启。 */
    if (s_sys.reset_notify) {
        s_sys.reset_notify();
        drv_at_uart_flush_tx();
    }
    esp_restart();
}

/* 关闭协处理器并进入深度睡眠。 */
static void on_sleep(const app_event_t *evt, void *ctx)
{
    /* 等待响应发送完成，再断电并进入 IO2 唤醒的深度睡眠。 */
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

/* 初始化系统状态机及 NTP 门禁定时器。 */
static esp_err_t app_system_init(void *ctx)
{
    /* 订阅系统状态机处理的全部应用事件。 */
    app_event_subscribe(APP_EVT_INFO_CHECK,                 on_info_check,              ctx);  /* 检查设备信息 */
    app_event_subscribe(APP_EVT_WIFI_CONNECT_START,         on_wifi_connect_start,      ctx);  /* 开始连接 Wi-Fi */
    app_event_subscribe(APP_EVT_WIFI_NOT_READY,             on_wifi_not_ready,          ctx);  /* Wi-Fi 不可用 */
    app_event_subscribe(APP_EVT_BLE_START,                  on_ble_start,               ctx);  /* 启动 BLE 配网 */
    app_event_subscribe(APP_EVT_NET_READY,                  on_net_ready,               ctx);  /* 网络获取 IP */
    app_event_subscribe(APP_EVT_NTP_SYNCED,                 on_ntp_synced,              ctx);  /* 系统时间同步完成 */
    app_event_subscribe(APP_EVT_CLOUD_CONNECT,              on_cloud_connect,           ctx);  /* 请求连接云服务 */
    app_event_subscribe(APP_EVT_AI_CLOUD_CONNECTED,         on_ai_cloud_connected,      ctx);  /* AI 云连接成功 */
    app_event_subscribe(APP_EVT_AI_CLOUD_DISCONNECTED,      on_ai_cloud_down,           ctx);  /* AI 云连接断开 */
    app_event_subscribe(APP_EVT_AI_CLOUD_ERROR,             on_ai_cloud_down,           ctx);  /* AI 云连接异常 */
    app_event_subscribe(APP_EVT_IOT_CLOUD_CONNECTED,        on_iot_cloud_connected,     ctx);  /* IoT 云连接成功 */
    app_event_subscribe(APP_EVT_IOT_CLOUD_DISCONNECTED,     on_iot_cloud_disconnected,  ctx);  /* IoT 云连接断开 */
    app_event_subscribe(APP_EVT_WAKEUP,                     on_wakeup,                  ctx);  /* 语音唤醒 */
    app_event_subscribe(APP_EVT_REBOOT,                     on_reboot,                  ctx);  /* 系统重启 */
    app_event_subscribe(APP_EVT_FACTORY_RESET,              on_factory_reset,           ctx);  /* 恢复出厂设置 */
    app_event_subscribe(APP_EVT_SLEEP,                      on_sleep,                   ctx);  /* 进入深度睡眠 */

    /* 创建 NTP 门禁超时定时器，失败时由联网事件直接放行。 */
    app_system_ctx_t *c = (app_system_ctx_t *)ctx;
    const esp_timer_create_args_t args = {
        .callback = on_ntp_gate_timeout,
        .arg      = c,
        .dispatch_method = ESP_TIMER_TASK,
        .name     = "ntp_gate",
    };
    esp_err_t err = esp_timer_create(&args, &c->ntp_gate_timer);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "Failed to create NTP gate timer: %s", esp_err_to_name(err));
        /* 定时器失败不阻断启动，联网后立即放行。 */
        c->ntp_gate_timer = NULL;
    }
    joyinside_log_info(TAG, "Init 'app_system': state machine subscribed (NTP gate on)");
    return ESP_OK;
}

/* 启动系统状态机的设备信息检查。 */
static esp_err_t app_system_start(void *ctx)
{
    /* 启动后触发设备信息检查。 */
    (void)ctx;
    return app_event_post(APP_EVT_INFO_CHECK);
}

static const app_service_t s_service = {
    .name = "app_system",
    .init = app_system_init,
    .start = app_system_start,
    .stop = NULL,
    .deinit = NULL,
    .ctx = &s_sys,
};

/* 返回系统服务生命周期描述符。 */
const app_service_t *app_system_service(void)
{
    /* 返回系统服务注册信息。 */
    return &s_service;
}

/* 返回当前设备主状态。 */
app_sys_state_t app_system_get_state(void)
{
    /* 返回当前系统状态。 */
    return s_sys.state;
}

/* 注册恢复出厂前的业务收尾回调。 */
void app_system_set_reset_teardown(void (*teardown)(void))
{
    /* 注册恢复出厂前的业务收尾回调。 */
    s_sys.reset_teardown = teardown;
}

/* 注册恢复出厂前的对端通知回调。 */
void app_system_set_reset_notify(void (*notify)(void))
{
    /* 注册恢复出厂前的对端通知回调。 */
    s_sys.reset_notify = notify;
}
