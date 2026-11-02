/*
 * ai_uplink.c — Opus 上行发送任务，接口见 ai_uplink.h。
 * 空闲时任务持续轮询；优先级高于 WS_CLIENT，避免低码率上行被长期饿死。
 */

#include "ai_uplink.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "joyinside_log.h"

#include "app_mem.h"
#include "app_task.h"
#include "app_task_prio.h"

#include "esp_heap_caps.h" /* 外部内存任务栈使用 MALLOC_CAP_SPIRAM */

#include "ai_ws_client.h"
#include "ai_session.h"
#include "drv_us673.h"

/* 标识音频上行模块输出的日志。 */
static const char *TAG = "ai_uplink";

/* 单帧 Opus 数据的最大接收字节数，等于驱动 ENCODE_DATA_MAX_LEN。 */
#define AI_UPLINK_OPUS_MAX 256
/* 等待驱动输出一帧编码数据的最长毫秒数。 */
#define AI_UPLINK_RECV_WAIT_MS 100

/* 保存 Opus 上行任务句柄，用于阻止重复初始化。 */
static TaskHandle_t s_task;

/**
 * @brief 持续接收 US673 Opus 帧并在会话就绪时上行。
 * @param[in] arg 未使用的任务参数。
 */
static void ai_uplink_task(void *arg)
{
    (void)arg;

    /* 暂存从 US673 接收的一帧 Opus 编码数据。 */
    uint8_t *opus = (uint8_t *)app_mem_alloc_psram(AI_UPLINK_OPUS_MAX);

    /* Opus 暂存区分配失败时，结束任务并释放任务栈。 */
    if (!opus)
    {
        joyinside_log_err(TAG, "OOM for opus scratch; uplink task exiting");
        s_task = NULL;
        vTaskDeleteWithCaps(NULL); /* 自删时释放外部内存任务栈 */
        return;
    }

    /* 持续接收编码帧，仅在会话就绪时上行。 */
    for (;;)
    {
        /* 记录本次从驱动接收的 Opus 帧字节数。 */
        int len = drv_us673_recv_encode(opus, AI_UPLINK_OPUS_MAX, AI_UPLINK_RECV_WAIT_MS);

        /* 未收到有效字节时，不执行本轮上行。 */
        if (len <= 0)
        {
            continue;
        }

        /* WebSocket 尚未连接，或对话会话尚未就绪时，丢弃当前帧。 */
        if (!ai_ws_client_is_connected() || !ai_session_is_chat_ready())
        {
            continue; /* 空闲后驱动会停止入队。 */
        }

        /* 已连接且会话就绪，但二进制帧发送失败时，记录本次丢帧。 */
        if (ai_ws_client_send_bin(opus, len) != ESP_OK)
        {
            joyinside_log_warn(TAG, "opus uplink send failed, dropped %d bytes", len);
        }
    }
}

/**
 * @brief 创建 Opus 上行发送任务。
 * @return 成功返回 ESP_OK；重复初始化或任务创建失败返回对应错误码。
 */
esp_err_t ai_uplink_init(void)
{
    /* 上行任务已存在时拒绝再次创建。 */
    if (s_task != NULL)
    {
        joyinside_log_err(TAG, "already initialised");
        return ESP_ERR_INVALID_STATE;
    }

    /* 定义 Opus 上行任务的入口、栈、优先级、核心和内存能力。 */
    const app_task_spec_t spec =
    {
        .name = "ai_send",
        .fn = ai_uplink_task,
        .stack_bytes = APP_TASK_STACK_AI_SEND,
        .priority = APP_TASK_PRIO_AI_SEND,
        .core_id = APP_TASK_CORE_ANY,
        .caps = MALLOC_CAP_SPIRAM,
    };

    /* 保存上行任务创建操作的结果。 */
    esp_err_t err = app_task_create(&spec, NULL, &s_task);

    /* 上行任务创建失败时，返回底层任务创建错误码。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "Failed to create uplink task: %s", esp_err_to_name(err));
        return err;
    }

    joyinside_log_info(TAG, "Init 'ai_uplink': opus send task up (prio %d)", APP_TASK_PRIO_AI_SEND);
    return ESP_OK;
}
