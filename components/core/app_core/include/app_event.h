/*
 * app_event.h — 基于 FreeRTOS 队列的类型化事件总线。
 *
 * 服务通过发布和订阅主题实现解耦；派发在主控制任务
 * app_event_run 中执行。
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "joyinside_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

/**
 * @brief 应用事件类型，0 保留为未设置
 */
typedef enum
{
    APP_EVT_NONE = 0,                           /*!< 保留值，不发布 */

    /* 启动与配网 */
    APP_EVT_INFO_CHECK,                         /*!< 校验设备身份和配置信息 */
    APP_EVT_WIFI_CONNECT_START,                 /*!< 开始连接 Wi-Fi */
    APP_EVT_WIFI_NOT_READY,                     /*!< Wi-Fi 正在连接、断开或连接失败 */
    APP_EVT_WIFI_STOP,                          /*!< 停止并断开 Wi-Fi */
    APP_EVT_PREPARE_INIT,                       /*!< 云连接前获取证书和 botid */
    APP_EVT_NET_READY,                          /*!< 已获取 IP，网络可用 */
    APP_EVT_NTP_SYNCED,                         /*!< NTP 时间已同步，数据为 uint64_t Unix 秒数 */
    APP_EVT_CLOUD_CONNECT,                      /*!< 开始连接云服务 */

    /* 云端连接状态 */
    APP_EVT_IOT_CLOUD_CONNECTED,                /*!< IoT 云已连接 */
    APP_EVT_IOT_CLOUD_DISCONNECTED,             /*!< IoT 云已断开 */
    APP_EVT_AI_CLOUD_CONNECTED,                 /*!< AI 对话云已连接 */
    APP_EVT_AI_CLOUD_DISCONNECTED,              /*!< AI 对话云已断开 */
    APP_EVT_AI_CLOUD_ERROR,                     /*!< AI 对话云连接异常 */

    /* 蓝牙配网 */
    APP_EVT_BLE_START,                          /*!< 启动蓝牙配网服务 */
    APP_EVT_BLE_STOP,                           /*!< 停止蓝牙配网服务 */

    /* 语音交互 */
    APP_EVT_WAKEUP,                             /*!< US673 上报唤醒词 */
    APP_EVT_NEAR_WAKE_WIN,                      /*!< 就近唤醒胜出或无需仲裁，开始响应 */
    APP_EVT_VOLUME_CHANGED,                     /*!< 音量已变化，数据为 int 最终音量值 */
    APP_EVT_AUDIO_ENABLE_CHANGED,               /*!< 麦克风使能状态已变化，数据为 uint8_t */
    APP_EVT_AI_REPLY_FINISHED,                  /*!< 云端回复播放完成，US673 命令 0x020D */
    APP_EVT_OFFLINE_KEYWORD,                    /*!< US673 上报离线命令词，数据为 UTF-8 原始字节 */
    APP_EVT_OFFLINE_ASR_TIMEOUT,                /*!< US673 离线识别窗口结束，命令 0x0120 */

    /* 系统控制 */
    APP_EVT_SYS_STATE_CHANGED,                  /*!< 系统状态已变化，数据为 uint8_t app_sys_state_t */
    APP_EVT_OTA_START,                          /*!< 开始组合或 MCU OTA，升级前停止有声书 */
    APP_EVT_MCU_OTA_END,                        /*!< MCU OTA 结束，恢复语音状态 */
    APP_EVT_REBOOT,                             /*!< 重启设备 */
    APP_EVT_FACTORY_RESET,                      /*!< 清除配置并重启 */
    APP_EVT_SLEEP,                              /*!< 进入深度睡眠，通过 IO2（EXT1）唤醒并复位 */

    APP_EVT_US673_RESTARTED,                    /*!< US673 在运行期间异常重新初始化 */
    APP_EVT_MAX,                                /*!< 边界值，不是有效事件 */
} app_event_id_t;

/**
 * @brief 队列元素内联携带的最大负载
 *
 *        更大的负载改存入事件总线持有的堆内存块
 *        （见 app_event_post_data / APP_EVENT_PAYLOAD_HEAP_MAX）。
 */
#define APP_EVENT_PAYLOAD_MAX                   128

/**
 * @brief 单个事件负载的硬上限
 *
 *        较大负载存入临时 PSRAM 块，并由事件总线在派发后释放；
 *        超过此上限的发布请求会被拒绝。
 */
#define APP_EVENT_PAYLOAD_HEAP_MAX              2048

/**
 * @brief 已入队事件，包含主题 id 和可选负载
 *
 *        负载位于 @c data 内联区或 @c heap 指向的事件总线持有的堆块中；
 *        整个使用期间均由事件总线管理，传给处理函数的指针仅在调用期间有效。
 */
typedef struct
{
    app_event_id_t id;                          /*!< 已发布的主题 */
    size_t         len;                         /*!< 负载字节数（0 表示无负载） */
    void          *heap;                        /*!< 非 NULL 时指向堆负载，否则负载内联 */
    uint8_t        data[APP_EVENT_PAYLOAD_MAX]; /*!< 内部字段：@c heap 为 NULL 时的内联负载 */
} app_event_t;

/**
 * @brief 获取事件负载指针，不区分内联或堆存储
 *
 * @param[in] evt 待读取负载的事件
 * @return 指向 @p evt->len 字节负载的指针；无负载时返回 NULL
 */
static inline const void *app_event_payload(const app_event_t *evt)
{
    return evt->heap ? evt->heap : (evt->len ? (const void *)evt->data : NULL);
}

/**
 * @brief 事件处理函数；在派发任务中调用，不得阻塞
 *
 * @param[in] evt 已派发事件；指针仅在本次调用期间有效
 * @param[in] ctx 订阅时提供的上下文
 */
typedef void (*app_event_handler_t)(const app_event_t *evt, void *ctx);

/**
 * @brief 初始化事件总线（队列和派发状态）；仅调用一次
 *
 * @note 不创建任务；派发通过调用方任务中的 app_event_run() 执行。
 * @return ESP_OK；队列分配失败时返回 ESP_ERR_NO_MEM
 */
esp_err_t app_event_init(void);

/**
 * @brief 订阅主题；相同的 (id, handler, ctx) 不重复操作
 *
 * @param[in] id 主题（0 < id < APP_EVT_MAX）
 * @param[in] handler 回调；必须非 NULL 且不得阻塞
 * @param[in] ctx 回传给处理函数的不透明上下文
 * @return ESP_OK、ESP_ERR_INVALID_ARG 或 JOYINSIDE_ERR_REGISTRY_FULL
 */
esp_err_t app_event_subscribe(app_event_id_t id, app_event_handler_t handler, void *ctx);

/**
 * @brief 移除订阅，必须匹配订阅时的三元组
 *
 * @param[in] id 主题（0 < id < APP_EVT_MAX）
 * @param[in] handler 订阅时使用的回调
 * @param[in] ctx 订阅时使用的上下文
 * @note 从下一个派发事件起生效；用于低功耗关机路径。
 * @return ESP_OK、ESP_ERR_INVALID_ARG 或 ESP_ERR_NOT_FOUND
 */
esp_err_t app_event_unsubscribe(app_event_id_t id, app_event_handler_t handler, void *ctx);

/**
 * @brief 非阻塞发布无负载主题
 *
 * @param[in] id 主题（0 < id < APP_EVT_MAX）
 * @return ESP_OK、ESP_ERR_INVALID_ARG；队列已满并丢弃事件时返回 ESP_ERR_NO_MEM
 */
esp_err_t app_event_post(app_event_id_t id);

/**
 * @brief 发布带负载主题；始终复制负载，所有权仍归调用方
 *
 * @param[in] id 主题（0 < id < APP_EVT_MAX）
 * @param[in] data 待复制负载；@p len 为 0 时可为 NULL
 * @param[in] len 负载长度（0 <= len <= APP_EVENT_PAYLOAD_HEAP_MAX）
 * @return ESP_OK、ESP_ERR_INVALID_ARG 或 ESP_ERR_NO_MEM（堆分配失败或队列已满，事件被丢弃）
 */
esp_err_t app_event_post_data(app_event_id_t id, const void *data, size_t len);

/**
 * @brief 在调用方任务中运行永久阻塞的派发循环
 *
 * @return 无返回值
 */
void app_event_run(void);

#ifdef __cplusplus
}
#endif
