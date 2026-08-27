/*
 * app_event.h — typed event bus on a FreeRTOS queue.
 *
 * Services decouple by posting/subscribing to topics; dispatch runs on the
 * main control task (app_event_run).
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "joyinside_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 应用事件类型，0 保留为未设置
 */
typedef enum {
    APP_EVT_NONE = 0,             /*!< 保留值，不发布 */

    /* 启动与配网 */
    APP_EVT_INFO_CHECK,           /*!< 校验设备身份和配置信息 */
    APP_EVT_WIFI_CONNECT_START,   /*!< 开始连接 Wi-Fi */
    APP_EVT_WIFI_NOT_READY,       /*!< Wi-Fi 正在连接、断开或连接失败 */
    APP_EVT_WIFI_STOP,            /*!< 停止并断开 Wi-Fi */
    APP_EVT_PREPARE_INIT,         /*!< 云连接前获取证书和 botid */
    APP_EVT_NET_READY,            /*!< 已获取 IP，网络可用 */
    APP_EVT_NTP_SYNCED,           /*!< NTP 时间已同步，数据为 uint64_t Unix 秒数 */
    APP_EVT_CLOUD_CONNECT,        /*!< 开始连接云服务 */

    /* 云端连接状态 */
    APP_EVT_IOT_CLOUD_CONNECTED,     /*!< IoT 云已连接 */
    APP_EVT_IOT_CLOUD_DISCONNECTED,  /*!< IoT 云已断开 */
    APP_EVT_AI_CLOUD_CONNECTED,      /*!< AI 对话云已连接 */
    APP_EVT_AI_CLOUD_DISCONNECTED,   /*!< AI 对话云已断开 */
    APP_EVT_AI_CLOUD_ERROR,          /*!< AI 对话云连接异常 */

    /* 蓝牙配网 */
    APP_EVT_BLE_START,            /*!< 启动蓝牙配网服务 */
    APP_EVT_BLE_STOP,             /*!< 停止蓝牙配网服务 */

    /* 语音交互 */
    APP_EVT_WAKEUP,               /*!< US673 上报唤醒词 */
    APP_EVT_NEAR_WAKE_WIN,        /*!< 就近唤醒胜出或无需仲裁，开始响应 */
    APP_EVT_VOLUME_CHANGED,       /*!< 音量已变化，数据为 int 音量值 */
    APP_EVT_AUDIO_ENABLE_CHANGED, /*!< 麦克风使能状态已变化，数据为 uint8_t */
    APP_EVT_AI_REPLY_FINISHED,    /*!< 云端回复播放完成，US673 命令 0x020D */
    APP_EVT_OFFLINE_KEYWORD,      /*!< US673 上报离线命令词，数据为 UTF-8 原始字节 */
    APP_EVT_OFFLINE_ASR_TIMEOUT,  /*!< US673 离线识别窗口结束，命令 0x0120 */

    /* 系统控制 */
    APP_EVT_SYS_STATE_CHANGED,    /*!< 系统状态已变化，数据为 uint8_t app_sys_state_t */
    APP_EVT_OTA_START,            /*!< 开始组合或 MCU OTA，升级前停止有声书 */
    APP_EVT_MCU_OTA_END,          /*!< MCU OTA 结束，恢复语音状态 */
    APP_EVT_REBOOT,               /*!< 重启设备 */
    APP_EVT_FACTORY_RESET,        /*!< 清除配置并重启 */
    APP_EVT_SLEEP,                /*!< 进入深度睡眠，通过 IO2（EXT1）唤醒并复位 */

    APP_EVT_US673_RESTARTED,      /*!< US673 在运行期间异常重新初始化 */
    APP_EVT_MAX,                  /*!< 边界值，不是有效事件 */
} app_event_id_t;

/**
 * @brief  Max payload carried inline (by value) in the queue element
 *
 *         Larger payloads spill to a bus-owned heap block instead
 *         (see app_event_post_data / APP_EVENT_PAYLOAD_HEAP_MAX).
 */
#define APP_EVENT_PAYLOAD_MAX  128

/**
 * @brief  Hard upper bound on a single event's payload
 *
 *         Larger payloads travel in a transient PSRAM block the bus frees
 *         after dispatch; posts above this cap are rejected.
 */
#define APP_EVENT_PAYLOAD_HEAP_MAX  2048

/**
 * @brief  A queued event: topic id plus optional payload
 *
 *         Payload is inline in @c data or in a bus-owned heap block at @c heap;
 *         the bus owns it for its whole life, so the pointer handed to
 *         handlers is valid only for the duration of the call.
 */
typedef struct {
    app_event_id_t id;    /*!< Topic that was posted */
    size_t         len;   /*!< Payload length in bytes (0 = no payload) */
    void          *heap;  /*!< Internal: bus-owned heap payload when non-NULL; else payload is inline */
    uint8_t        data[APP_EVENT_PAYLOAD_MAX];  /*!< Internal: inline payload when @c heap is NULL */
} app_event_t;

/**
 * @brief  Payload pointer for an event, regardless of inline/heap storage
 *
 * @return  Pointer to @p evt->len payload bytes, or NULL when no payload
 */
static inline const void *app_event_payload(const app_event_t *evt)
{
    return evt->heap ? evt->heap : (evt->len ? (const void *)evt->data : NULL);
}

/**
 * @brief  Event handler; invoked on the dispatch task, must not block
 *
 * @param[in]  evt  Dispatched event; pointer valid only for this call
 * @param[in]  ctx  Context supplied at subscribe time
 */
typedef void (*app_event_handler_t)(const app_event_t *evt, void *ctx);

/**
 * @brief  Initialise the event bus (queue + dispatch state); call once
 *
 * @note   No task is created; dispatch runs via app_event_run() on the caller's task.
 *
 * @return  ESP_OK, or ESP_ERR_NO_MEM if the queue could not be allocated
 */
esp_err_t app_event_init(void);

/**
 * @brief  Subscribe a handler to a topic; same (id, handler, ctx) is a no-op
 *
 * @param[in]  id       Topic (0 < id < APP_EVT_MAX)
 * @param[in]  handler  Callback; must be non-NULL and non-blocking
 * @param[in]  ctx      Opaque context passed back to the handler
 *
 * @return  ESP_OK, ESP_ERR_INVALID_ARG, or JOYINSIDE_ERR_REGISTRY_FULL
 */
esp_err_t app_event_subscribe(app_event_id_t id, app_event_handler_t handler, void *ctx);

/**
 * @brief  Remove a subscription (must match the subscribe-time triple)
 *
 * @note   Visible to the next dispatched event; for the low-power shutdown path.
 *
 * @return  ESP_OK, ESP_ERR_INVALID_ARG, or ESP_ERR_NOT_FOUND
 */
esp_err_t app_event_unsubscribe(app_event_id_t id, app_event_handler_t handler, void *ctx);

/**
 * @brief  Post a topic, no payload (non-blocking)
 *
 * @return  ESP_OK, ESP_ERR_INVALID_ARG, or ESP_ERR_NO_MEM if the queue is full (dropped)
 */
esp_err_t app_event_post(app_event_id_t id);

/**
 * @brief  Post a topic with a payload (always copied; caller keeps ownership)
 *
 * @param[in]  id    Topic (0 < id < APP_EVT_MAX)
 * @param[in]  data  Payload to copy, or NULL when @p len is 0
 * @param[in]  len   Payload length (0 <= len <= APP_EVENT_PAYLOAD_HEAP_MAX)
 * @return  ESP_OK, ESP_ERR_INVALID_ARG, or ESP_ERR_NO_MEM (heap fail / queue full, dropped)
 */
esp_err_t app_event_post_data(app_event_id_t id, const void *data, size_t len);

/**
 * @brief  Run the dispatch loop on the calling task (blocks forever)
 */
void app_event_run(void);

#ifdef __cplusplus
}
#endif
