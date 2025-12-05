#ifndef __JOYINSIDE_H
#define __JOYINSIDE_H

#include <stdint.h>

uint64_t joyinside_get_timestamp_ms(void);
uint64_t joyinside_get_timestamp_sec(void);

void joyinside_timestamp_ms_str(char buf[32]);
void joyinside_timestamp_sec_str(char buf[32]);

void joyinside_date_ms_str(char buf[32]);
void joyinside_date_sec_str(char buf[32]);

#endif