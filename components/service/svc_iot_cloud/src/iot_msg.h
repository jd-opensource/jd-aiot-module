/*
 * iot_msg.h — xiot control-link callbacks (message dispatch + connect state).
 * Both callbacks run on the xcp_client worker thread, NOT the event-pump task.
 */

#pragma once

#include "xcp_client.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  xcp_client message callback (xcp_msg_cb_t).
 *
 * @param[in]  ctx    xcp_client internal context (unused; use param to reply)
 * @param[in]  msg    Parsed inbound cloud message
 * @param[in]  param  The xcp_client handle (registered at notify time)
 */
void iot_msg_dispatch(void *ctx, xiot_cloud_msg_t *msg, void *param);

/**
 * @brief  xcp_client connect-state callback (xcp_connect_evt_cb_t).
 *
 * @param[in]  param       The xcp_client handle (registered at notify time)
 * @param[in]  is_connect  Non-zero when the link came up, zero when it dropped
 */
void iot_connect_cb(void *param, int is_connect);

#ifdef __cplusplus
}
#endif
