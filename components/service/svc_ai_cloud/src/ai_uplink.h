/*
 * Opus uplink send task: loops on drv_us673_recv_encode() and, when connected
 * and chat-ready, forwards each frame via ai_ws_client_send_bin(). Pre-ready
 * utterances sit in the driver's encode queue and flush once the gate opens.
 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Create the opus uplink send task
 *
 * @note   Second call while running returns ESP_ERR_INVALID_STATE.
 *
 * @return ESP_OK, ESP_ERR_INVALID_STATE, ESP_ERR_NO_MEM, or a task-create failure
 */
esp_err_t ai_uplink_init(void);

#ifdef __cplusplus
}
#endif
