#include "at_uart_service.h"
#include "at_cmd_ids.h"

#include <stdint.h>
#include <string.h>

#include "joyinside_log.h"

#include "app_event.h"
#include "app_system.h"
#include "drv_at_uart.h"
#include "drv_us673.h"
#include "at_commands.h"
#include "at_factory.h"

/* ========================== svc_at_uart 框架卡 ==========================
 * 职责：AT 控制协议服务入口——把驱动收到的 AT 帧按命令域分流，并把主动事件上报给模组
 *
 *   来源（入口 3）                    关键链路（本模块）                     去向（出口 2）
 * ① AT 帧（drv_at_uart 异步回调）─► on_at_command ─┬─[0x0F 域]─► at_factory_dispatch ─► 产测命令
 *                                                 └─► at_commands_dispatch ──────────► 普通命令
 * ② 事件总线 5 项 ─► on_sys_state_changed ─┬─► drv_at_uart_raw_send ─► 模组
 *                    on_ntp_synced ────────┤
 *                    on_volume_changed ────┤
 *                    on_audio_enable_changed┤
 *                    on_wakeup_notify ─────┘
 * ③ 系统复位通知 ──► on_reset_notify ──────────────────────────────────► drv_at_uart_raw_send
 *
 * [前置条件] 动作 ID 高字节为 0x0F 时走产测命令表，其余走普通命令表
 * 时序：drv_at_uart_init → 注册原始透传两端 → 注册复位通知 → 按上表顺序订阅 5 个事件
 * 文件职责：at_uart_service.c 分流与上报 | at_commands.c 普通命令语义 | at_factory.c 产测命令语义
 * ====================================================================== */

/* 日志输出使用的模块标签。 */
static const char *TAG = "svc_at_uart";

/* 入口前向声明：服务描述符引用它，定义在文件末尾。 */
static esp_err_t svc_at_uart_init(void *ctx);

/* AT UART 服务的静态描述符。 */
static const app_service_t s_service =
{
    .name = "svc_at_uart",
    .init = svc_at_uart_init,
    .start = NULL,
    .stop = NULL,
    .deinit = NULL,
    .ctx = NULL,
};

/**
 * @brief 向命令层转交物模型回调。
 * @param cb 物模型帧处理回调，传入 NULL 可清除。
 * @param ctx 回传给处理回调的上下文。
 * @return 无返回值。
 */
void svc_at_uart_set_spec_handler(at_uart_async_cb_t cb, void *ctx)
{
    at_commands_set_spec_handler(cb, ctx);
}

/**
 * @brief 向命令层转交 OTA 回调。
 * @param cb OTA 请求处理回调，传入 NULL 可清除。
 * @param ctx 回传给处理回调的上下文。
 * @return 无返回值。
 */
void svc_at_uart_set_ota_handler(at_uart_async_cb_t cb, void *ctx)
{
    at_commands_set_ota_handler(cb, ctx);
}

/**
 * @brief 向命令层转交对话回调。
 * @param cb 对话命令处理回调，传入 NULL 可清除。
 * @param ctx 回传给处理回调的上下文。
 * @return 无返回值。
 */
void svc_at_uart_set_dialogue_handler(at_uart_async_cb_t cb, void *ctx)
{
    at_commands_set_dialogue_handler(cb, ctx);
}

/**
 * @brief 按命令域分流普通命令与产测命令。
 * @param action_id 入站命令动作 ID。
 * @param payload 入站命令载荷，可为 NULL。
 * @param len 入站命令载荷长度。
 * @param ctx 串口驱动回调上下文，本函数不使用。
 * @return 无返回值。
 */
static void on_at_command(uint16_t action_id, const uint8_t *payload, uint16_t len, void *ctx)
{
    (void)ctx;
    /* 动作 ID 高字节属于 0x0F 产测域时交给产测命令表。 */
    if ((action_id & 0xFF00) == 0x0F00)
    {
        at_factory_dispatch(action_id, payload, len);
        return;
    }
    at_commands_dispatch(action_id, payload, len);
}

/* ── 由 app_event 主题驱动的主动通知（设备到模组）──────────────────────────
    回调运行于事件泵任务；drv_at_uart_raw_send 仅入队，因此不会阻塞。 */

/**
 * @brief 校验系统状态事件并通知模块。
 * @param evt 系统状态变化事件。
 * @param ctx 事件订阅上下文，本函数不使用。
 * @return 无返回值。
 */
static void on_sys_state_changed(const app_event_t *evt, void *ctx)
{
    (void)ctx;
    uint8_t st = 0; /* 待通知模块的系统状态值。 */
    const void *payload = app_event_payload(evt); /* 系统状态事件载荷。 */
    /* 载荷长度不符或载荷地址为空时拒绝发送无效状态。 */
    if (evt->len != sizeof(st) || payload == NULL)
    {
        joyinside_log_warn(TAG, "System state changed: missing payload");
        return;
    }
    memcpy(&st, payload, sizeof(st));
    drv_at_uart_raw_send(AT_CMD_MODEL_STATUS_CHANGE, &st, 1);
}

/**
 * @brief 校验时间事件并按大端序通知模块。
 * @param evt NTP 时间同步事件。
 * @param ctx 事件订阅上下文，本函数不使用。
 * @return 无返回值。
 */
static void on_ntp_synced(const app_event_t *evt, void *ctx)
{
    (void)ctx;
    uint64_t t = 0; /* 事件携带的同步时间秒值。 */
    const void *payload = app_event_payload(evt); /* NTP 同步事件载荷。 */
    /* 载荷长度不符或载荷地址为空时拒绝发送无效时间。 */
    if (evt->len != sizeof(t) || payload == NULL)
    {
        joyinside_log_warn(TAG, "NTP synced: missing payload");
        return;
    }
    memcpy(&t, payload, sizeof(t));
    uint32_t seconds = (uint32_t)t; /* 协议使用的低 32 位秒数。 */
    uint8_t buf[4] = /* 按大端序编码的四字节时间载荷。 */
    {
        (uint8_t)((seconds >> 24) & 0xFF),
        (uint8_t)((seconds >> 16) & 0xFF),
        (uint8_t)((seconds >> 8) & 0xFF),
        (uint8_t)(seconds & 0xFF),
    };
    drv_at_uart_raw_send(AT_CMD_TIME_SYNC, buf, sizeof(buf));
}

/**
 * @brief 校验音量事件并通知模块。
 * @param evt 音量变化事件。
 * @param ctx 事件订阅上下文，本函数不使用。
 * @return 无返回值。
 */
static void on_volume_changed(const app_event_t *evt, void *ctx)
{
    (void)ctx;
    int vol = 0; /* 事件携带的整型音量值。 */
    const void *payload = app_event_payload(evt); /* 音量变化事件载荷。 */
    /* 载荷长度不符或载荷地址为空时拒绝发送无效音量。 */
    if (evt->len != sizeof(vol) || payload == NULL)
    {
        joyinside_log_warn(TAG, "Volume changed: missing payload");
        return;
    }
    memcpy(&vol, payload, sizeof(vol));
    uint8_t v = (uint8_t)vol; /* 协议使用的单字节音量值。 */
    /* AT 发送队列拒绝通知时记录失败。 */
    if (!drv_at_uart_raw_send(AT_CMD_VOL_CHANGE_NOTIFY, &v, 1))
    {
        joyinside_log_warn(TAG, "Volume notify dropped: %d", vol);
    }
}

/**
 * @brief 校验音频使能事件并通知模块。
 * @param evt 音频使能状态变化事件。
 * @param ctx 事件订阅上下文，本函数不使用。
 * @return 无返回值。
 */
static void on_audio_enable_changed(const app_event_t *evt, void *ctx)
{
    (void)ctx;
    uint8_t en = 0; /* 待通知模块的音频使能值。 */
    const void *payload = app_event_payload(evt); /* 音频使能事件载荷。 */
    /* 载荷长度不符或载荷地址为空时拒绝发送无效状态。 */
    if (evt->len != sizeof(en) || payload == NULL)
    {
        joyinside_log_warn(TAG, "Audio enable changed: missing payload");
        return;
    }
    memcpy(&en, payload, sizeof(en));
    drv_at_uart_raw_send(AT_CMD_AUDIO_ENABLE_NOTIFY, &en, 1);
}

/**
 * @brief 向模块发送复位通知。
 * @return 无返回值。
 */
static void on_reset_notify(void)
{
    (void)drv_at_uart_raw_send(AT_CMD_RESET_NOTIFY_REQ, NULL, 0);
}

/**
 * @brief 在模组被唤醒时向主机下发唤醒状态。
 *
 * @param evt 唤醒事件，本回调无需读取事件数据。
 * @param ctx 事件订阅上下文，本回调不使用。
 * @return 无返回值。
 */
static void on_wakeup_notify(const app_event_t *evt, void *ctx)
{
    (void)evt;
    (void)ctx;
    /* 0x0413 载荷长度固定为 0，唤醒原因不随帧下发。 */
    (void)drv_at_uart_raw_send(AT_CMD_WAKEUP_NOTIFY, NULL, 0);
}

/**
 * @brief 初始化底层串口并注册命令入口与主动通知事件。
 * @param ctx 服务初始化上下文，本函数不使用。
 * @return ESP_OK 表示初始化成功，其他值表示串口初始化失败。
 */
static esp_err_t svc_at_uart_init(void *ctx)
{
    (void)ctx;
    drv_at_uart_config_t cfg = /* 底层串口驱动初始化配置。 */
    {
        .async_cb = on_at_command,
    };
    esp_err_t err = drv_at_uart_init(&cfg); /* 底层串口初始化结果。 */
    /* 底层串口初始化失败时终止服务初始化。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "Init failed: drv_at_uart_init returned %s", esp_err_to_name(err));
        return err;
    }

    /* 建立 PC 与 US673 之间的双向原始数据通道。 */
    drv_at_uart_set_raw_passthrough(drv_us673_bridge_active, drv_us673_bridge_forward);
    drv_us673_set_bridge_host_sink(drv_at_uart_usj_write_raw);

    /* 注册系统复位通知出口。 */
    app_system_set_reset_notify(on_reset_notify);

    /* 订阅需经 AT 上报的主动通知事件。 */
    app_event_subscribe(APP_EVT_SYS_STATE_CHANGED, on_sys_state_changed, NULL);
    app_event_subscribe(APP_EVT_NTP_SYNCED, on_ntp_synced, NULL);
    app_event_subscribe(APP_EVT_VOLUME_CHANGED, on_volume_changed, NULL);
    app_event_subscribe(APP_EVT_AUDIO_ENABLE_CHANGED, on_audio_enable_changed, NULL);
    app_event_subscribe(APP_EVT_WAKEUP, on_wakeup_notify, NULL);

    joyinside_log_info(TAG, "Init 'svc_at_uart': control-plane UART up");
    return ESP_OK;
}

/**
 * @brief 返回 AT UART 服务定义。
 * @return AT UART 服务的静态描述符。
 */
const app_service_t *svc_at_uart_service(void)
{
    return &s_service;
}
