/*
 * at_commands.h — AT control-plane command table (svc_at_uart internal).
 *
 * Every non-factory inbound AT command is registered in s_cmd_table in
 * at_commands.c. Commands whose real ownership belongs to another service are
 * represented here by thin callback handlers, so the AT command table stays in
 * one place without pulling domain logic into svc_at_uart.
 */

#pragma once

#include <stdint.h>

#include "drv_at_uart.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Register a handler for object-model uplink frames from the MCU host
 */
void at_commands_set_spec_handler(at_uart_async_cb_t cb, void *ctx);

/**
 * @brief  Register a handler for the READ_OTA_START request from the MCU host
 */
void at_commands_set_ota_handler(at_uart_async_cb_t cb, void *ctx);

/**
 * @brief  Register a handler for dialogue / audio-linkage command frames
 */
void at_commands_set_dialogue_handler(at_uart_async_cb_t cb, void *ctx);

/**
 * @brief  Dispatch one inbound non-factory AT frame to its command handler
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
