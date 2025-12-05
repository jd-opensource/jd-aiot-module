
#include <stdio.h>
#include <stdint.h>

#include <sys/time.h>

uint64_t joyinside_get_timestamp_ms(void)
{
    struct timeval tv;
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

