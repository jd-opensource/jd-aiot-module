/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef _CRON_ALARM_H
#define _CRON_ALARM_H

#include "joyinside_err.h"

char *alarm_job_get_schedule(int job_index);
bool alarm_job_get_enable(int job_index);
char *alarm_job_get_text(int job_index);
bool alarm_job_get_used(int job_index);
int alarm_job_get_mode(int job_index);
int alarm_job_get_play_mode(int job_index);

void alarm_play_stop();
joyinside_err_t cron_alarm_job_modify(int index, 
                                        char *schedule,
                                        bool enable,
                                        bool used,
                                        uint8_t play_mode,
                                        uint8_t alarm_mode,
                                        int _alarm_text_len,
                                        char *_alarm_text);
joyinside_err_t cron_alarm_init();

joyinside_err_t cron_alarm_deinit();

joyinside_err_t cron_alarm_file_remove_all();

#endif