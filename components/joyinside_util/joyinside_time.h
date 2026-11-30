/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef __JOYINSIDE_H
#define __JOYINSIDE_H

#include <stdint.h>

uint64_t joyinside_get_tick_ms(void);

uint64_t joyinside_get_timestamp_ms(void);
uint64_t joyinside_get_timestamp_sec(void);

void joyinside_timestamp_ms_str(char buf[32]);
void joyinside_timestamp_sec_str(char buf[32]);

void joyinside_date_ms_str(char buf[32]);
void joyinside_date_sec_str(char buf[32]);

int joyinside_random_string(char *str, int length);

typedef struct {
    int year;       // 年，例如 2026
    int month;      // 月，1~12
    int day;        // 日，1~31
    int hour;       // 时，0~23
    int minute;     // 分，0~59
    int second;     // 秒，0~60
    int weekday;    // 星期，0~6（周日为0）
} system_time_t;

/**
 * @brief 获取系统当前本地时间
 *
 * @param time 输出时间结构体
 * @return 0 成功，其他 失败
 */
int system_time_get(system_time_t *time);

/**
 * @brief 生成UUID字符串
 * 
 * @param uuid 用于存储生成的UUID的字符数组，长度应至少为37字节(36个字符+结束符)
 * @return int 成功返回0，失败返回非0值
 */
#define UUID_STRING_LEN 36
int uuid_generate(char uuid[UUID_STRING_LEN+1]);

#endif