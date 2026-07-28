/*
 * iot_spec.h — xiot object-model <-> AT control-plane bridge.
 *
 * Ports the reference uart_protocol/spec_protocol.c into the clean-room. It sits
 * between the xiot control cloud (xcp_client, svc_iot_cloud) and the MCU host on
 * the AT UART (drv_at_uart):
 *
 *   Downlink (cloud IQ query -> device): read/write property and invoke-action
 *   queries arriving via iot_msg. Module-owned properties (device info, Wi-Fi,
 *   speaker) are answered locally; MCU-owned properties/actions are forwarded to
 *   the host over drv_at_uart and answered asynchronously from the response.
 *
 *   Uplink (MCU host -> cloud): PROP_CHANGE / EVENT_TRIGGER / PROP_NOTIFY report
 *   frames from the host are translated into xiot messages and sent to the cloud.
 *
 * The downlink entry points run on the xcp_client worker thread; the uplink
 * handler and the async response callbacks run on the drv_at_uart RX task. Both
 * reach the cloud via the shared xcp_client handle (iot_cloud_get_client()).
 *
 * Deferred: TIMER-service properties (batch 4 device_timer) are declined with a
 * not-supported status until that lands. The OTA action is handled by iot_msg
 * (combined firmware + the XMODEM bridge), not here.
 */

#pragma once

#include <stdint.h>

#include "xcp_client.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Create the notify-all poll timer and register the uplink AT handler.
 *
 * @note   Call once from svc_iot_cloud init. Wires svc_at_uart to route
 *         object-model report frames here.
 */
void iot_spec_init(void);

/**
 * @brief  Handle a cloud read-property IQ query (downlink).
 *
 * @note   Runs on the xcp_client worker thread. Module properties reply
 *         immediately; MCU properties are forwarded and replied to from the
 *         host response callback.
 *
 * @param[in]  id      IQ id to echo in the reply
 * @param[in]  params  Parsed read-property query
 */
void iot_spec_prop_read(const char *id, xiot_query_read_prop_params_t *params);

/**
 * @brief  Handle a cloud write-property IQ query (downlink).
 *
 * @param[in]  id      IQ id to echo in the reply
 * @param[in]  params  Parsed write-property query
 */
void iot_spec_prop_write(const char *id, xiot_query_write_prop_params_t *params);

/**
 * @brief  Handle a cloud invoke-action IQ query for a non-OTA service (downlink).
 *
 * @note   The OTA service (siid == AC_SRV_OTA) is handled by the caller; this
 *         forwards the action to the MCU host and replies from its response.
 *
 * @param[in]  id      IQ id to echo in the reply
 * @param[in]  params  Parsed invoke-action query
 */
void iot_spec_invoke_action(const char *id, xiot_query_action_params_t *params);

/**
 * @brief  (Re)arm the one-shot timer that asks the MCU host to report all props.
 *
 * @note   Called on connect (short delay for the first poll) and after a
 *         property-notify (long back-off on success, short retry on failure).
 *
 * @param[in]  timeout_sec  Seconds until the next full-property request
 */
void iot_spec_arm_notify_all(int32_t timeout_sec);

#ifdef __cplusplus
}
#endif
