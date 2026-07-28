/*
 * iot_msg.h — xiot control-link callbacks (message dispatch + connect state).
 *
 * These are the two callbacks registered with xcp_client_register_notify. Both
 * run on the xcp_client worker thread, NOT the app event-pump task.
 *
 * S2.4 scope: connection plane + a healthy protocol skeleton. Object-model
 * property/action/children queries are answered with safe empty/decline
 * responses (so the cloud's IQ queries do not hang) but carry no real data yet
 * — S2.5 (object model) and S2.7 (spec protocol) fill in the bodies.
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
