/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef __SPEC_PROTOCOL_H__
#define __SPEC_PROTOCOL_H__

#include "xiot_protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

void protocol_result_release(void *user_data);

void protocol_prop_change_rsp(uint8_t result);

void protocol_prop_change(uint8_t *payload, uint16_t payload_len, void *user_data);

void protocol_event_notify_rsp(uint8_t result);

void protocol_event_notify(uint8_t *payload, uint16_t payload_len, void *user_data);

void protocol_prop_notify_rsp(uint8_t result);

void protocol_prop_notify(uint8_t *payload, uint16_t payload_len, void *user_data);

void protocol_req_notify_all();

void protocol_req_notify_all_resp_cb(uint8_t *payload, uint16_t payload_len, void *user_data);

void protocol_prop_read_rsp_cb(uint8_t *payload, uint16_t payload_len, void *user_data);

void protocol_prop_read(const char *id, xiot_query_read_prop_params_t *read_prop_params);

void protocol_prop_write_rsp_cb(uint8_t *payload, uint16_t payload_len, void *user_data);

void protocol_prop_write(const char *id, xiot_query_write_prop_params_t *write_prop_params);

void protocol_invoke_action_rsp_cb(uint8_t *payload, uint16_t payload_len, void *user_data);

void protocol_invoke_action(const char *id, xiot_query_action_params_t *action_in);

#ifdef __cplusplus
}
#endif




#endif