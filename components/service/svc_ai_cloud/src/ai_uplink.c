/*
 * ai_uplink.c — opus uplink send task. See ai_uplink.h.
 *
 * Clean-room rewrite of the reference send_task (joyinside.c joyinside_cloud_send_task):
 * the driver gates uplink enqueue at the source by chat_active, so this task
 * needs no event group — it blocks on recv_encode with a short timeout and
 * self-spins when idle. When connected + chat-ready, each opus frame is written
 * through the ai_ws_client send contract (WO-02, internally serialised).
 *
 * Priority is APP_TASK_PRIO_AI_SEND (9): kept above WS_CLIENT so the low-rate
 * (~16 kbps) opus uplink is never starved (per approved decision — lesson #5's
 * flooding mechanism is about high-rate CDN pulls, not this uplink).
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

    /* ai_send stack in PSRAM: this task only marshals opus frames between the
       US673 driver and the WS send contract — no ISR/DMA context — so an
       external-memory stack is safe and reclaims ~8K internal SRAM (matches the
       legacy layout, where the equivalent uplink task also lived in PSRAM). */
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
