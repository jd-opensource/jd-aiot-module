/*
 * ai_uplink.c — opus uplink send task. See ai_uplink.h.
 * Self-spins when idle; prio above WS_CLIENT so the low-rate uplink is never starved.
 */

#include "ai_uplink.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "joyinside_log.h"

#include "app_mem.h"
#include "app_task.h"
#include "app_task_prio.h"

#include "esp_heap_caps.h"   /* MALLOC_CAP_SPIRAM for the external-memory task stack */

#include "ai_ws_client.h"
#include "ai_session.h"
#include "ai_dialogue.h"
#include "ai_chat_timer.h"
#include "drv_us673.h"

static const char *TAG = "ai_uplink";

#define AI_UPLINK_OPUS_MAX      256   /* == driver ENCODE_DATA_MAX_LEN */
#define AI_UPLINK_RECV_WAIT_MS  100

static TaskHandle_t s_task;

static void ai_uplink_task(void *arg)
{
    (void)arg;
    uint8_t *opus = (uint8_t *)app_mem_alloc_psram(AI_UPLINK_OPUS_MAX);
    if (!opus) {
        joyinside_log_err(TAG, "OOM for opus scratch; uplink task exiting");
        s_task = NULL;
        vTaskDeleteWithCaps(NULL);   /* PSRAM stack (spec.caps): free it on self-delete */
        return;
    }

    for (;;) {
        int len = drv_us673_recv_encode(opus, AI_UPLINK_OPUS_MAX, AI_UPLINK_RECV_WAIT_MS);
        if (len <= 0) {
            continue;
        }
        /* 用户正在说话:对话期间刷新静默窗口,防止 ASR 往返过久导致会话误超时 */
        if (ai_dialogue_is_active()) {
            ai_chat_timer_tick();
        }
        if (!ai_ws_client_is_connected() || !ai_session_is_chat_ready()) {
            continue;   /* not ready: drop this frame, the driver stops enqueuing when idle */
        }
        if (ai_ws_client_send_bin(opus, len) != ESP_OK) {
            joyinside_log_warn(TAG, "opus uplink send failed, dropped %d bytes", len);
        }
    }
}

esp_err_t ai_uplink_init(void)
{
    if (s_task != NULL) {
        joyinside_log_err(TAG, "already initialised");
        return ESP_ERR_INVALID_STATE;
    }

    /* Task only marshals opus frames (no ISR/DMA context), so a PSRAM stack is
       safe and reclaims ~8K internal SRAM. */
    const app_task_spec_t spec = {
        .name        = "ai_send",
        .fn          = ai_uplink_task,
        .stack_bytes = APP_TASK_STACK_AI_SEND,
        .priority    = APP_TASK_PRIO_AI_SEND,
        .core_id     = APP_TASK_CORE_ANY,
        .caps        = MALLOC_CAP_SPIRAM,
    };
    esp_err_t err = app_task_create(&spec, NULL, &s_task);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "Failed to create uplink task: %s", esp_err_to_name(err));
        return err;
    }

    joyinside_log_info(TAG, "Init 'ai_uplink': opus send task up (prio %d)", APP_TASK_PRIO_AI_SEND);
    return ESP_OK;
}
