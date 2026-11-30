/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include <sys/time.h>
#include <strings.h>
#include <stdarg.h>

#include "joyinside_log.h"
#include "joyinside_time.h"

#define HAS__JS_LOG_COLORS 1
#ifdef HAS__JS_LOG_COLORS
#define _JS_LOG_COLOR_BLACK     "30"
#define _JS_LOG_COLOR_RED       "31"
#define _JS_LOG_COLOR_GREEN     "32"
#define _JS_LOG_COLOR_BROWN     "33"
#define _JS_LOG_COLOR_BLUE      "34"
#define _JS_LOG_COLOR_PURPLE    "35"
#define _JS_LOG_COLOR_CYAN      "36"
#define _JS_LOG_COLOR(COLOR)    "\033[0;" COLOR "m"
#define _JS_LOG_BOLD(COLOR)     "\033[1;" COLOR "m"
#define _JS_LOG_RESET_COLOR     "\033[0m"
#define _JS_LOG_COLOR_E         _JS_LOG_COLOR(_JS_LOG_COLOR_RED) 
#define _JS_LOG_COLOR_W         _JS_LOG_COLOR(_JS_LOG_COLOR_BROWN)
#define _JS_LOG_COLOR_I         _JS_LOG_COLOR(_JS_LOG_COLOR_GREEN)
#define _JS_LOG_COLOR_D         ""
#define _JS_LOG_COLOR_V         ""
#else //HAS__JS_LOG_COLORS
#define _JS_LOG_COLOR_E         ""
#define _JS_LOG_COLOR_W         ""
#define _JS_LOG_COLOR_I         ""
#define _JS_LOG_COLOR_D         ""
#define _JS_LOG_COLOR_V         ""
#define _JS_LOG_RESET_COLOR     ""
#endif //HAS__JS_LOG_COLORS


static int _joyinside_log_level = JOYINSIDE_LOG_LEVEL_VERBOSE;
static joyinside_log_func_t __joyinside_log_func = printf;

int joyinside_log_get_level(void)
{
    return _joyinside_log_level;
}

void joyinside_log_set_level(int level)
{
    _joyinside_log_level = level;
}

void joyinside_log_set_func(joyinside_log_func_t func)
{
    __joyinside_log_func = func;
}

#define BYTES_PER_LINE 16
void joyinside_log_printf_hex(int level, const void *buf, int len)
{
    if (level < _joyinside_log_level) {
        return;
    }

    int i, j;
    unsigned char *b = (unsigned char *)buf;
    char outbuf[128] = {0x00};
    for (i = 0; i < len; i += BYTES_PER_LINE) {
        memset(outbuf, 0, sizeof(outbuf));
        snprintf(outbuf, sizeof(outbuf), "%08x  ", i);
        for (j = 0; j < BYTES_PER_LINE; j++) {
            if (i + j < len) {
                snprintf(outbuf + strlen(outbuf),
                         sizeof(outbuf) - strlen(outbuf),
                         "%02x ", b[i + j]);
            } else {
                snprintf(outbuf + strlen(outbuf),
                         sizeof(outbuf) - strlen(outbuf),
                         "-- ");
            }
        }
        snprintf(outbuf + strlen(outbuf),
                 sizeof(outbuf) - strlen(outbuf),
                 "%c", '|');
        for (j = 0; j < 16; j++)
        {
            snprintf(outbuf + strlen(outbuf),
                     sizeof(outbuf) - strlen(outbuf),
                     "%c", isprint(b[i + j]) ? b[i + j] : '.');
        }
        snprintf(outbuf + strlen(outbuf),
                 sizeof(outbuf) - strlen(outbuf),
                 "%c", '|');
        joyinside_log_printf(level, "%s\n", outbuf);
    }
}

void joyinside_log_printf(int level, const char *fmt, ...)
{
    if ( level < _joyinside_log_level ) {
        return;
    }

    #define LOG_BUF_SIZE 256
    char buf[LOG_BUF_SIZE] = {0x00};

    int b_len = 0;
    va_list ap;
    va_start(ap, fmt);
    b_len += vsnprintf(buf + b_len, LOG_BUF_SIZE - b_len - 1, fmt, ap);
    if (b_len < 0) {
        return;
    }
    if (b_len >= LOG_BUF_SIZE) {
        b_len = LOG_BUF_SIZE - 1;
    }
    va_end(ap);
    if (b_len < 0) {
        return;
    }
    if (b_len >= LOG_BUF_SIZE ) 
        b_len = LOG_BUF_SIZE -1;
    while (b_len > 0 && (buf[b_len - 1] == '\n' || buf[b_len - 1] == '\r')) {
        b_len--;
    }
    buf[b_len] = '\0';
    
    char *color = "\0";
    char *level_str = "\0";

    switch (level)
    {
    case JOYINSIDE_LOG_LEVEL_VERBOSE:
        color = _JS_LOG_COLOR_V;
        level_str = "V";
        break;
    case JOYINSIDE_LOG_LEVEL_DEBUG:
        color = _JS_LOG_COLOR_D;
        level_str = "D";
        break;
    case JOYINSIDE_LOG_LEVEL_INFO:
        color = _JS_LOG_COLOR_I;
        level_str = "I";
        break;
    case JOYINSIDE_LOG_LEVEL_WARNING:
        color = _JS_LOG_COLOR_W;
        level_str = "W";
        break;
    case JOYINSIDE_LOG_LEVEL_ERROR:
        color = _JS_LOG_COLOR_E;
        level_str = "E";
        break;
    }

    char time_str[32] = {0x00};
    joyinside_date_ms_str(time_str);
    __joyinside_log_func("%s[%s][%s]: %s%s\n", color, level_str, time_str, buf, _JS_LOG_RESET_COLOR);

    return;
}
