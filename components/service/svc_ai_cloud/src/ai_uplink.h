/*
 * ai_uplink.h — opus uplink send task (svc_ai_cloud internal).
 *
 * The AI_SEND task that carries recorded opus frames to the cloud. It loops on
 * drv_us673_recv_encode() and, once the link is connected and the session is
 * chat-ready, forwards each frame via ai_ws_client_send_bin() (WO-02).
 *
 * The driver already gates uplink enqueue at the source by chat_active, so the
 * encode queue only fills during a dialog; the task self-spins on the
 * recv_encode timeout when idle. The pre-ready first utterance is held in the
 * encode queue and flushed naturally once chat-ready flips true — no explicit
 * kick needed.
 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Create the opus uplink send task
 *
 * @note   Task priority is APP_TASK_PRIO_AI_SEND (see app_task_prio.h). Idempotent
 *         guard: a second call while the task exists returns ESP_ERR_INVALID_STATE.
 *
 * @return
 *       - ESP_OK                 Task created
 *       - ESP_ERR_INVALID_STATE  Already initialised
 *       - ESP_ERR_NO_MEM         Scratch buffer or task creation failed
 *       - (other esp_err_t)      Underlying task-create failure code
 */
esp_err_t ai_uplink_init(void);

#ifdef __cplusplus
}
#endif
