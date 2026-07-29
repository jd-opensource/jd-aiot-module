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

/* All logging macros require a TAG (module name) as the first argument, so
 * output can be attributed to a module and per-tag runtime level control works
 * (esp_log_level_set / joyinside_log_set_level_tag).
 *
 * The macros forward to joyinside_log_printf_tag(), which bridges to ESP-IDF's
 * esp_log_writev(). Formatting happens inside ESP-IDF's log buffer, NOT on the
 * caller's stack — so a logging call no longer consumes ~512B of stack the way
 * the old joyinside_log_printf did.
 *
 * Level letter, timestamp, and TAG are prepended by
 * joyinside_log_printf_tag() itself. A small 32B time buffer + a 256B
 * line buffer live on the callee side (NOT propagated to callers), which
 * is acceptable even on low-stack tasks (e.g. the 2KB event-pump). No
 * ANSI color codes are emitted since this project ships with
 * CONFIG_LOG_COLORS off. */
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

/* Runtime level control (no reflash needed to enable debug logs):
 *   joyinside_log_set_level(ERROR)           — silence everything but errors (global)
 *   joyinside_log_set_level_tag("ai_session", DEBUG) — open one module while the
 *                                                        rest stays quiet
 *
 * Backed by ESP-IDF esp_log_level_set(); the wildcard "*" sets the global floor. */
void joyinside_log_set_level(int level);
void joyinside_log_set_level_tag(const char *tag, int level);

/* Silence ESP-IDF's own chatty component logs (nvs / wifi / esp_netif_lwip /
 * event / websocket_client / transport_ws / RANDOM / esp-tls / efuse / gpio /
 * intr_alloc / phy_init / ...). The project runs with the global floor at
 * VERBOSE so business logs (joyinside_log_*) are fully open; without this,
 * every IDF component also emits its DEBUG/VERBOSE output and floods the
 * console. Call once near startup, after joyinside_log_set_level(). Only IDF
 * built-in tags are muted — to debug a transport, raise that one tag back up
 * with joyinside_log_set_level_tag() (or a temporary esp_log_level_set()). */
void joyinside_log_silence_idf_noise(void);

/* Tagged core implementation. Callers should use the macros above rather than
 * calling this directly. */
void joyinside_log_printf_tag(int level, const char *tag, const char *fmt, ...);

/* Hex dump helper. Carries no TAG (it is a diagnostic utility); internally
 * emits under the fixed tag "hex". */
void joyinside_log_printf_hex(int level, const void *buf, int len);

#endif
