#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include <sys/time.h>
#include <strings.h>
#include <stdarg.h>

#include "freertos/freertos.h"
#include "freertos/task.h"

#include "joyinside_log.h"
#include "joyinside_time.h"

#define HAS_LOG_COLORS 1
#ifdef HAS_LOG_COLORS
#define LOG_COLOR_BLACK     "30"
#define LOG_COLOR_RED       "31"
#define LOG_COLOR_GREEN     "32"
#define LOG_COLOR_BROWN     "33"
#define LOG_COLOR_BLUE      "34"
#define LOG_COLOR_PURPLE    "35"
#define LOG_COLOR_CYAN      "36"
#define LOG_COLOR(COLOR)    "\033[0;" COLOR "m"
#define LOG_BOLD(COLOR)     "\033[1;" COLOR "m"
#define LOG_RESET_COLOR     "\033[0m"
#define LOG_COLOR_E         LOG_COLOR(LOG_COLOR_RED) 
#define LOG_COLOR_W         LOG_COLOR(LOG_COLOR_BROWN)
#define LOG_COLOR_I         LOG_COLOR(LOG_COLOR_GREEN)
#define LOG_COLOR_D         ""
#define LOG_COLOR_V         ""
#else //HAS_LOG_COLORS
#define LOG_COLOR_E         ""
#define LOG_COLOR_W         ""
#define LOG_COLOR_I         ""
#define LOG_COLOR_D         ""
#define LOG_COLOR_V         ""
#define LOG_RESET_COLOR     ""
#endif //HAS_LOG_COLORS


static int _joyinside_log_level = JOYINSIDE_LOG_LEVEL_VERBOSE;
static joyinside_log_func_t __joyinside_log_func = printf;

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
    va_end(ap);
    while (buf[b_len - 1] == '\n' || buf[b_len - 1] == '\r') {
        b_len--;
    }
    buf[b_len] = '\0';
    
    char *color = "\0";
    char *level_str = "\0";

    switch (level)
    {
    case JOYINSIDE_LOG_LEVEL_VERBOSE:
        color = LOG_COLOR_V;
        level_str = "V";
        break;
    case JOYINSIDE_LOG_LEVEL_DEBUG:
        color = LOG_COLOR_D;
        level_str = "D";
        break;
    case JOYINSIDE_LOG_LEVEL_INFO:
        color = LOG_COLOR_I;
        level_str = "I";
        break;
    case JOYINSIDE_LOG_LEVEL_WARNING:
        color = LOG_COLOR_W;
        level_str = "W";
        break;
    case JOYINSIDE_LOG_LEVEL_ERROR:
        color = LOG_COLOR_E;
        level_str = "E";
        break;
    }

    char time_str[32] = {0x00};
    joyinside_date_ms_str(time_str);
    __joyinside_log_func("%s[%s][%s]: %s%s\n", color, level_str, time_str, buf, LOG_RESET_COLOR);

    return;
}
