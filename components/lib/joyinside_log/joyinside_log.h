#ifndef _JOYINSIDE_LOG_H
#define _JOYINSIDE_LOG_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

/* Log levels. Values are internal to this module; mapped to ESP-IDF levels
 * inside joyinside_log_printf_tag(). Keep the order (V<D<I<W<E) so callers can
 * compare numerically. */
enum {
    JOYINSIDE_LOG_LEVEL_VERBOSE = 0,
    JOYINSIDE_LOG_LEVEL_DEBUG,
    JOYINSIDE_LOG_LEVEL_INFO,
    JOYINSIDE_LOG_LEVEL_WARNING,
    JOYINSIDE_LOG_LEVEL_ERROR,
};

/* Macros forward to joyinside_log_printf_tag(), which bridges to ESP-IDF's
 * esp_log_writev(). Formatting happens in the callee's 256B buffer, NOT on
 * the caller's stack; tag, level letter and timestamp are prepended there. */
#ifndef joyinside_log_verbose
#define joyinside_log_verbose(tag, fmt, ...) joyinside_log_printf_tag(JOYINSIDE_LOG_LEVEL_VERBOSE, tag, fmt, ##__VA_ARGS__)
#endif

#ifndef joyinside_log_debug
#define joyinside_log_debug(tag, fmt, ...) joyinside_log_printf_tag(JOYINSIDE_LOG_LEVEL_DEBUG, tag, fmt, ##__VA_ARGS__)
#endif

#ifndef joyinside_log_info
#define joyinside_log_info(tag, fmt, ...) joyinside_log_printf_tag(JOYINSIDE_LOG_LEVEL_INFO, tag, fmt, ##__VA_ARGS__)
#endif

#ifndef joyinside_log_warn
#define joyinside_log_warn(tag, fmt, ...) joyinside_log_printf_tag(JOYINSIDE_LOG_LEVEL_WARNING, tag, fmt, ##__VA_ARGS__)
#endif

#ifndef joyinside_log_err
#define joyinside_log_err(tag, fmt, ...) joyinside_log_printf_tag(JOYINSIDE_LOG_LEVEL_ERROR, tag, fmt, ##__VA_ARGS__)
#endif

/* Runtime level control: global floor via "*", or per-tag overrides.
 * Backed by esp_log_level_set(). */
void joyinside_log_set_level(int level);
void joyinside_log_set_level_tag(const char *tag, int level);

/* Mute ESP-IDF's own chatty component logs so the console stays readable.
 * Call once after joyinside_log_set_level(); raise an individual tag to debug it. */
void joyinside_log_silence_idf_noise(void);

/* Core implementation; use the macros above. */
void joyinside_log_printf_tag(int level, const char *tag, const char *fmt, ...);

/* Hex dump helper; emits under the fixed tag "hex". */
void joyinside_log_printf_hex(int level, const void *buf, int len);

/* Print a long buffer (e.g. a multi-KB WS JSON frame) without the 256B clamp:
   splits it into fixed-size continuation lines. len<0 means strlen(data).
   Always emits at least one line (even for len==0). */
void joyinside_log_write_raw(int level, const char *tag, const char *data, int len);

#endif
