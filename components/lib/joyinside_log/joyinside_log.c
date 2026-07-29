#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <stdarg.h>

#include "esp_log.h"
#include "esp_log_level.h"

#include "joyinside_log.h"
#include "joyinside_time.h"

/* joyinside_log bridges to ESP-IDF's v1 log pipeline (CONFIG_LOG_VERSION=1).
 *
 * Why this shape:
 *  - D8 (stack blowout): the previous joyinside_log_printf() formatted into a
 *    512B stack buffer (plus a 32B time buffer) on the *caller's* stack, and
 *    deep call chains with multiple log sites could approach the limit on
 *    low-stack tasks (e.g. the 2KB event-pump).
 *
 *    The current implementation still uses a small stack buffer inside
 *    joyinside_log_printf_tag() itself (32B time + 256B line), but this
 *    is on the SINGLE callee side — NOT propagated per-call-site. The old
 *    design had every call site (macro expansion) doing vsnprintf into a
 *    512B buffer, which consumed stack proportional to call depth. Now
 *    only one buffer exists in the call chain, so the worst-case stack
 *    consumption is bounded.
 *
 *  - D2 (dual log systems): output now goes through the single ESP-IDF pipe,
 *    so timestamps / colors / level filtering are unified with the new-layer
 *    code that already used ESP_LOGx.
 *
 *  - Level mapping: joyinside's V/D/I/W/E (0..4) differ from ESP-IDF's
 *    VERBOSE/DEBUG/INFO/WARN/ERROR, so map explicitly before forwarding. */

static esp_log_level_t level_to_esp(int level)
{
    switch (level) {
    case JOYINSIDE_LOG_LEVEL_VERBOSE: return ESP_LOG_VERBOSE;
    case JOYINSIDE_LOG_LEVEL_DEBUG:   return ESP_LOG_DEBUG;
    case JOYINSIDE_LOG_LEVEL_INFO:    return ESP_LOG_INFO;
    case JOYINSIDE_LOG_LEVEL_WARNING: return ESP_LOG_WARN;
    case JOYINSIDE_LOG_LEVEL_ERROR:   return ESP_LOG_ERROR;
    default:                          return ESP_LOG_INFO;
    }
}

static char level_letter(int level)
{
    switch (level) {
    case JOYINSIDE_LOG_LEVEL_VERBOSE: return 'V';
    case JOYINSIDE_LOG_LEVEL_DEBUG:   return 'D';
    case JOYINSIDE_LOG_LEVEL_INFO:    return 'I';
    case JOYINSIDE_LOG_LEVEL_WARNING: return 'W';
    case JOYINSIDE_LOG_LEVEL_ERROR:   return 'E';
    default:                          return 'I';
    }
}

void joyinside_log_set_level(int level)
{
    /* Wildcard tag sets the global floor. Per-tag overrides (set_level_tag)
     * survive on top of this. */
    esp_log_level_set("*", level_to_esp(level));
}

void joyinside_log_set_level_tag(const char *tag, int level)
{
    if (!tag) {
        return;
    }
    esp_log_level_set(tag, level_to_esp(level));
}

void joyinside_log_silence_idf_noise(void)
{
    /* ESP-IDF built-in components whose DEBUG/VERBOSE output floods the console
     * when the global floor is VERBOSE. Mute each to WARN so genuine failures
     * (read errors, handshake errors, deauth) still surface. Add/remove tags
     * here as needed — this is the single place that owns IDF noise control.
     *
     * Note: "wifi" is intentionally NOT in this list — it is shared with the
     * project's own wifi_manager (TAG="wifi"), whose INFO logs (associate /
     * got-IP / DHCP) are wanted. Raising it would silence those too. */
    static const char * const noisy_tags[] = {
        "nvs",
        "esp_netif_lwip",
        "esp_netif_handlers",
        "esp_netif_objects",
        "wifi_init",
        "wifi_init_default",
        "event",
        "efuse",
        "efuse_init",
        "phy_init",
        "gpio",
        "intr_alloc",
        "temperature_sensor",
        "esp-tls",
        "esp-tls-mbedtls",
        "esp-x509-crt-bundle",
        "transport_base",
        "transport_ws",
        "websocket_client",
        "HTTP_CLIENT",      /* per-4KB-block DEBUG floods the console during OTA download */
        "RANDOM",
        "spi_flash",
        "heap_init",
        "esp_psram",
        "octal_psram",
        "mmu_psram",
        "pp",
        "net80211",
        "boot",
        "esp_image",
        "qio_mode",
        "cpu_start",
        "app_init",
        "main_task",
        "sleep_gpio",
    };
    for (size_t i = 0; i < sizeof(noisy_tags) / sizeof(noisy_tags[0]); i++) {
        esp_log_level_set(noisy_tags[i], ESP_LOG_WARN);
    }
}

void joyinside_log_printf_tag(int level, const char *tag, const char *fmt, ...)
{
    /* Render user fmt+args into a small buffer (256B) on the stack here —
     * this is the only buffer in the call chain, not per-call-site.
     * Then prepend "[level_letter] [date_ms] tag: " and forward the
     * assembled line through esp_log_write(). The level + tag are
     * passed as a complete string so the Python monitor can parse them.
     *
     * The buffer (256B) is the same size ESP-IDF's own v2 esp_log_format()
     * uses for its prefix; total stack cost: 256B + 32B time + ~48B
     * for ESP-IDF's internal log format buffer = ~336B, well below the
     * old 512B + per-call-site overhead. */

    /* Pre-check: if the tag's runtime level is below our own level,
     * bail early — no need to render the message. */
    if (tag && esp_log_level_get(tag) < level_to_esp(level)) {
        return;
    }

    char time_str[32];
    joyinside_date_ms_str(time_str);  /* → "07-27 20:08:07.147" */

    char line_buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line_buf, sizeof(line_buf), fmt, ap);
    va_end(ap);

    /* vsnprintf returns "would-have-written" length; clamp to actual
     * buffer size on truncation (prevents out-of-bounds access). */
    if (n < 0) {
        n = 0;
    }
    if (n >= (int)sizeof(line_buf)) {
        n = (int)sizeof(line_buf) - 1;
    }

    /* Strip trailing newline — we append our own "\n" via the output
     * format below. Callers may pass "\n" in fmt (macro appends it),
     * or may not (legacy code). Handled neutrally. */
    while (n > 0 && (line_buf[n - 1] == '\n' || line_buf[n - 1] == '\r')) {
        line_buf[--n] = '\0';
    }

    esp_log_write(level_to_esp(level), tag ? tag : "joyinside",
                  "%c [%s] %s: %s\n",
                  level_letter(level),
                  time_str,
                  tag ? tag : "joyinside",
                  line_buf);
}

#define BYTES_PER_LINE 16
void joyinside_log_printf_hex(int level, const void *buf, int len)
{
    if (buf == NULL || len <= 0) {
        return;
    }

    /* Build one line at a time on a small stack buffer. A hex line is bounded:
     * 8 offset + 48 hex + 2 fences + 16 ascii = ~74B. Prepend the same
     * "L [time] tag: " prefix as joyinside_log_printf_tag() so hex lines carry
     * a timestamp and stay visually consistent with normal log lines. With the
     * ~26B prefix the line fits in 128B, but bump to 160B for headroom. */
    static const char *TAG = "hex";
    esp_log_level_t esp_lvl = level_to_esp(level);
    if (esp_log_level_get(TAG) < esp_lvl) {
        return;
    }

    char time_str[32];
    joyinside_date_ms_str(time_str);  /* → "07-27 20:08:07.147" */
    char prefix[48];
    snprintf(prefix, sizeof(prefix), "%c [%s] %s: ",
             level_letter(level), time_str, TAG);

    int i, j;
    unsigned char *b = (unsigned char *)buf;
    char outbuf[160] = {0x00};
    for (i = 0; i < len; i += BYTES_PER_LINE) {
        memset(outbuf, 0, sizeof(outbuf));
        snprintf(outbuf, sizeof(outbuf), "%s%08x  ", prefix, i);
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
        for (j = 0; j < 16; j++) {
            snprintf(outbuf + strlen(outbuf),
                     sizeof(outbuf) - strlen(outbuf),
                     "%c", isprint(b[i + j]) ? b[i + j] : '.');
        }
        snprintf(outbuf + strlen(outbuf),
                 sizeof(outbuf) - strlen(outbuf),
                 "%c", '|');
        esp_log_write(esp_lvl, TAG, "%s\n", outbuf);
    }
}
