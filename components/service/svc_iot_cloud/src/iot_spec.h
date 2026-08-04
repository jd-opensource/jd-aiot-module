/*
 * iot_spec.h — xiot object-model <-> AT control-plane bridge.
 * Downlink: cloud queries answered locally or forwarded to the MCU host;
 * uplink: host reports -> xiot messages. xcp worker thread / AT UART RX task.
 */

#pragma once

#include <stdint.h>

#include "xcp_client.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Create the notify-all poll timer and register the uplink AT handler.
 * @note  Call once from svc_iot_cloud init.
 */
void iot_spec_init(void);

/**
 * @brief Handle a cloud read-property IQ query (downlink).
 * @note  Runs on the xcp_client worker thread; MCU props reply via host callback.
 * @param[in] id      IQ id to echo in the reply
 * @param[in] params  Parsed read-property query
 */
void iot_spec_prop_read(const char *id, xiot_query_read_prop_params_t *params);

/**
 * @brief Handle a cloud write-property IQ query (downlink).
 * @param[in] id      IQ id to echo in the reply
 * @param[in] params  Parsed write-property query
 */
void iot_spec_prop_write(const char *id, xiot_query_write_prop_params_t *params);

/**
 * @brief Handle a cloud invoke-action IQ query for a non-OTA service (downlink).
 * @note  OTA (AC_SRV_OTA) is handled by the caller; this forwards to the MCU host.
 * @param[in] id      IQ id to echo in the reply
 * @param[in] params  Parsed invoke-action query
 */
void iot_spec_invoke_action(const char *id, xiot_query_action_params_t *params);

/**
 * @brief (Re)arm the one-shot timer asking the MCU host to report all props.
 * @note  Called on connect and after property-notify (back-off/retry).
 * @param[in] timeout_sec Seconds until the next full-property request
 */
void iot_spec_arm_notify_all(int32_t timeout_sec);

#ifdef __cplusplus
}
#endif
