/*
 * at_commands.h — AT control-plane command table (svc_at_uart internal).
 *
 * Port of the legacy protocol.c dispatch table, restricted to the local,
 * self-contained commands (identity/version/MAC/volume/status/reset). Each
 * inbound REQ is matched to a handler that replies with its RSP over
 * drv_at_uart. Cloud/dialog, IoT spec, OTA, factory and US673-passthrough
 * commands are deferred to later phases.
 */

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Dispatch one inbound AT frame to its command handler
 *
 * @note   Runs on the drv_at_uart RX task; handlers reply synchronously and
 *         must not block.
 *
 * @param[in]  action_id  Frame action id (REQ)
 * @param[in]  payload    Frame payload (valid only during the call; may be NULL)
 * @param[in]  len        Payload length
 */
void at_commands_dispatch(uint16_t action_id, const uint8_t *payload, uint16_t len);

#ifdef __cplusplus
}
#endif
