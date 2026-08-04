
#include <stdio.h>
#include <stdint.h>
#include <inttypes.h>
#include <sys/time.h>
#include <esp_random.h>

#include "joyinside_time.h"

#include "joyinside_log.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "js_time";

uint64_t joyinside_get_tick_ms(void)
{
    /* 全程 uint64: xTaskGetTickCount() 是 uint32, ~42.9 天(1ms tick)时若先按 32 位
       乘 portTICK_PERIOD_MS 会溢出。先扩到 uint64 再乘, 消除溢出与 (int) cast 的
       有符号 UB。这是全工程定时器基准(joyinside_timer 依赖它做到期判断)。 */
    return ((uint64_t)xTaskGetTickCount()) * portTICK_PERIOD_MS;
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
    joyinside_log_debug(TAG, "Starting UUID generation");
    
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
    joyinside_log_debug(TAG, "UUID generated successfully");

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

