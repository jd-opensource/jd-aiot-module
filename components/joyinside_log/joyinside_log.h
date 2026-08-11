#ifndef _JOYINSIDE_LOG_H
#define _JOYINSIDE_LOG_H

#include <stdio.h>
#include <stdlib.h>

enum {
    JOYINSIDE_LOG_LEVEL_VERBOSE = 0,
    JOYINSIDE_LOG_LEVEL_DEBUG,
    JOYINSIDE_LOG_LEVEL_INFO,
    JOYINSIDE_LOG_LEVEL_WARNING,
    JOYINSIDE_LOG_LEVEL_ERROR,
};

#define JOYINSIDE_KV_LOG_LEVEL      "log_level"

#ifndef joyinside_log_verbose
#define joyinside_log_verbose(fmt, ...) joyinside_log_printf(JOYINSIDE_LOG_LEVEL_VERBOSE, fmt, ##__VA_ARGS__)
#endif

#ifndef joyinside_log_debug
#define joyinside_log_debug(fmt, ...) joyinside_log_printf(JOYINSIDE_LOG_LEVEL_DEBUG, fmt, ##__VA_ARGS__)
#endif

#ifndef joyinside_log_info
#define joyinside_log_info(fmt, ...) joyinside_log_printf(JOYINSIDE_LOG_LEVEL_INFO, fmt, ##__VA_ARGS__)
#endif

#ifndef  joyinside_log_warn
#define joyinside_log_warn(fmt, ...) joyinside_log_printf(JOYINSIDE_LOG_LEVEL_WARNING, fmt, ##__VA_ARGS__)
#endif

#ifndef joyinside_log_err
#define joyinside_log_err(fmt, ...) joyinside_log_printf(JOYINSIDE_LOG_LEVEL_ERROR, fmt, ##__VA_ARGS__)
#endif

int joyinside_log_get_level(void);

void joyinside_log_set_level(int level);

typedef int (*joyinside_log_func_t)(const char *fmt, ...);
void joyinside_log_set_func(joyinside_log_func_t func);

void joyinside_log_printf(int level, const char *fmt, ...);

void joyinside_log_printf_hex(int level, const void *buf, int len);

#endif

