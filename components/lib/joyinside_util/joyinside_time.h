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

/**
 * @brief 生成UUID字符串
 * 
 * @param uuid 用于存储生成的UUID的字符数组，长度应至少为37字节(36个字符+结束符)
 * @return int 成功返回0，失败返回非0值
 */
#define UUID_STRING_LEN 36
int uuid_generate(char uuid[UUID_STRING_LEN+1]);

#endif