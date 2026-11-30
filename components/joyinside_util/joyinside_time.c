/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include <stdio.h>
#include <stdint.h>
#include <inttypes.h>
#include <sys/time.h>
#include <esp_random.h>
#include <time.h>

#include "joyinside_time.h"

#include "joyinside_log.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

uint64_t joyinside_get_tick_ms(void)
{
    uint64_t tick_count = xTaskGetTickCount() * ((int)portTICK_PERIOD_MS); // 返回Tick数
    return tick_count;
}

uint64_t joyinside_get_timestamp_ms(void)
{
    struct timeval tv = {0x00};
    gettimeofday(&tv, NULL);
    uint64_t timestamp = (uint64_t)tv.tv_sec * 1000 + (uint64_t)tv.tv_usec / 1000;
    return timestamp;
}

uint64_t joyinside_get_timestamp_sec(void)
{
    return joyinside_get_timestamp_ms()/1000;
}

void joyinside_timestamp_ms_str(char buf[32])
{
    snprintf(buf, 32, "%llu", (unsigned long long)(joyinside_get_timestamp_ms()));
    return;
}

void joyinside_timestamp_sec_str(char buf[32])
{
    snprintf(buf, 32, "%llu", (unsigned long long)(joyinside_get_timestamp_sec()));
    return;
}

void joyinside_date_ms_str(char buf[32])
{
    struct timeval tv;
    struct tm timeinfo;

    gettimeofday(&tv, NULL);
    localtime_r(&tv.tv_sec, &timeinfo);

    snprintf(buf, 32,
                "%02d-%02d %02d:%02d:%02d.%03ld",
                (unsigned int)timeinfo.tm_mon + 1,
                (unsigned int)timeinfo.tm_mday,
                (unsigned int)timeinfo.tm_hour,
                (unsigned int)timeinfo.tm_min,
                (unsigned int)timeinfo.tm_sec,
                (unsigned long)tv.tv_usec / 1000);
    return;
}

void joyinside_date_sec_str(char buf[32])
{
    struct timeval tv;
    struct tm timeinfo;

    gettimeofday(&tv, NULL);
    localtime_r(&tv.tv_sec, &timeinfo);

    snprintf(buf, 32,
                "%02d-%02d %02d:%02d:%02d",
                (unsigned int)timeinfo.tm_mon + 1,
                (unsigned int)timeinfo.tm_mday,
                (unsigned int)timeinfo.tm_hour,
                (unsigned int)timeinfo.tm_min,
                (unsigned int)timeinfo.tm_sec);
}

int joyinside_random_number(int min, int max)
{
    uint32_t random_value = esp_random();
    return min + (random_value % (max - min + 1));
}

int joyinside_random()
{
    return esp_random();
}

// 随机生成字符串函数
int joyinside_random_string(char *str, int length)
{
    if (!str || length <= 0) {
        return -1;
    }
    const char charset[] = "123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
    int charset_size = sizeof(charset) - 1;

    for (int i = 0; i < length; i++) {
        int index = joyinside_random_number(0, charset_size - 1);
        str[i] = charset[index];
    }

    str[length] = '\0';
    return 0;
}


// 生成 UUID
int uuid_generate(char uuid[UUID_STRING_LEN+1])
{
    joyinside_log_debug("Starting UUID generation");
    
    // 使用esp_timer获取高精度时间戳
    int64_t timestamp = joyinside_get_timestamp_ms();
    
    // 使用时间戳的低32位作为time_low
    uint32_t time_low = (uint32_t)(timestamp & 0xFFFFFFFF);
    
    // 使用时间戳的高16位作为time_mid
    uint16_t time_mid = (uint16_t)((timestamp >> 32) & 0xFFFF);
    
    // 设置version 4 (随机生成)并使用esp_random()作为time_hi
    uint16_t time_hi_and_version = (uint16_t)(joyinside_random() & 0x0FFF) | 0x4000;
    
    // 设置变体位(RFC 4122)并使用esp_random()
    uint8_t clock_seq_hi_and_reserved = (uint8_t)((joyinside_random() & 0x3F) | 0x80);
    uint8_t clock_seq_low = (uint8_t)(joyinside_random() & 0xFF);
    
    // 生成随机node值
    uint8_t node[6];
    uint32_t random_value = joyinside_random();
    for (int i = 0; i < 6; i++) {
        if (i % 4 == 0) {
            random_value = joyinside_random();
        }
        node[i] = (uint8_t)(random_value >> ((i % 4) * 8));
    }
    joyinside_log_debug("UUID generated successfully");

    snprintf(uuid, UUID_STRING_LEN+1, "%08"PRIx32"-%04"PRIx16"-%04"PRIx16"-%02x%02x-%02x%02x%02x%02x%02x%02x",
        time_low,
        time_mid,
        time_hi_and_version,
        clock_seq_hi_and_reserved,
        clock_seq_low,
        node[0], node[1], node[2],
        node[3], node[4], node[5]);
    
    uuid[UUID_STRING_LEN] = '\0';

    return 0;
}

int system_time_get(system_time_t *time)
{
    if (time == NULL) {
        return -1;
    }

    struct timeval tv;
    struct tm tm_now;

    // 获取当前时间
    if (gettimeofday(&tv, NULL) != 0) {
        return false;
    }

    if (localtime_r(&tv.tv_sec, &tm_now) == NULL) {
        return false;
    }

    time->year        = tm_now.tm_year + 1900;
    time->month       = tm_now.tm_mon + 1;
    time->day         = tm_now.tm_mday;
    time->hour        = tm_now.tm_hour;
    time->minute      = tm_now.tm_min;
    time->second      = tm_now.tm_sec;
    time->weekday     = tm_now.tm_wday;
    
    return 0;
}