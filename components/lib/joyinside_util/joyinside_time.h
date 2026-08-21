#ifndef __JOYINSIDE_H
#define __JOYINSIDE_H

#include <stdbool.h>
#include <stdint.h>

uint64_t joyinside_get_tick_ms(void);

uint64_t joyinside_get_timestamp_ms(void);
uint64_t joyinside_get_timestamp_sec(void);
bool joyinside_time_is_valid(void);

void joyinside_timestamp_ms_str(char buf[32]);
void joyinside_timestamp_sec_str(char buf[32]);

void joyinside_date_ms_str(char buf[32]);
void joyinside_date_sec_str(char buf[32]);

int joyinside_random_string(char *str, int length);

/**
 * @brief  Generate a v4 UUID string.
 * @param[out] uuid  37-byte buffer (36 chars + NUL)
 * @return 0 on success, non-zero on failure.
 */
#define UUID_STRING_LEN 36
int uuid_generate(char uuid[UUID_STRING_LEN+1]);

#endif