/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef _MODULE_SPEC_H
#define _MODULE_SPEC_H

#include "xiot_protocol.h"

void service_timer_notify();
void service_timer_change(int prop_count, int piids[]);
void service_timer_read(int piid, xiot_prop_result_t *result);
void service_timer_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result);

void service_devinfo_notify();
void service_devinfo_read(int piid, xiot_prop_result_t *result);

void service_wifi_notify();
void service_wifi_read(int piid, xiot_prop_result_t *result);

void service_speaker_notify();
void service_speaker_change(int prop_count, int piids[]);
void service_speaker_read(int piid, xiot_prop_result_t *result);
void service_speaker_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result);

void service_mic_change(int prop_count, int piids[]);
void service_mic_read(int piid, xiot_prop_result_t *result);
void service_mic_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result);

void service_joyinside_notify();
void service_joyinside_change(int prop_count, int piids[]);
void service_joyinside_read(int piid, xiot_prop_result_t *result);
void service_joyinside_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result);

void service_alarm_notify();
void service_alarm_change(int prop_count, int piids[]);
void service_alarm_read(int piid, xiot_prop_result_t *result);
void service_alarm_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result);

void module_propites_notify();

#endif