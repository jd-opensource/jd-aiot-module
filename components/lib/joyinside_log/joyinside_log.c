#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <stdarg.h>

#include "esp_log.h"
#include "esp_log_level.h"

#include "joyinside_log.h"
#include "joyinside_time.h"

/* Bridges joyinside_log to ESP-IDF's v1 log pipe. Maps V/D/I/W/E levels to
   ESP-IDF levels and renders each line in one small callee-side buffer. */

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
    /* "*" sets the global floor; per-tag overrides survive on top. */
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
    /* Wi-Fi 协议栈全部静音(所有 wifi 协议栈日志都不打):D 级日志
       (bcnd/eb 等)在 UART0 115200 下刷屏,阻塞 Wi-Fi 任务拖慢下载。 */
    static const char * const wifi_stack_tags[] = {
        "wifi",
        "wifi_init",
        "wifi_init_default",
        "pp",
        "net80211",
        "phy_init",
    };
    for (size_t i = 0; i < sizeof(wifi_stack_tags) / sizeof(wifi_stack_tags[0]); i++) {
        esp_log_level_set(wifi_stack_tags[i], ESP_LOG_NONE);
    }

    /* 其余 noisy IDF 组件压到 WARN,真实故障仍可见。 */
    static const char * const noisy_tags[] = {
        "nvs",
        "esp_netif_lwip",
        "esp_netif_handlers",
        "esp_netif_objects",
        "event",
        "efuse",
        "efuse_init",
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
        /* httpd 每收一帧 WS/HTTP 都打 DEBUG(httpd/httpd_txrx/httpd_parse/httpd_sess/httpd_uri/httpd_ws),
           录音与播放期间持续刷屏;压到 WARN 后正常握手不再输出,真实错误仍可见。 */
        "httpd",
        "httpd_txrx",
        "httpd_parse",
        "httpd_sess",
        "httpd_uri",
        "httpd_ws",
        "RANDOM",
        "spi_flash",
        "heap_init",
        "esp_psram",
        "octal_psram",
        "mmu_psram",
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
    /* Format into one small stack buffer (the only buffer in the call chain),
       then forward the assembled line to esp_log_write. */

    /* Skip if the tag's runtime level filters this message out. */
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

    /* Clamp vsnprintf's would-have-written length to the buffer size. */
    if (n < 0) {
        n = 0;
    }
    if (n >= (int)sizeof(line_buf)) {
        n = (int)sizeof(line_buf) - 1;
    }

    /* Strip trailing newline; the output format appends its own. */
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

void joyinside_log_write_raw(int level, const char *tag, const char *data, int len)
{
    if (!data) {
        return;
    }
    if (len < 0) {
        len = (int)strlen(data);
    }
    esp_log_level_t esp_lvl = level_to_esp(level);
    if (esp_log_level_get(tag) < esp_lvl) {
        return;
    }

    char time_str[32];
    joyinside_date_ms_str(time_str);
    esp_log_write(esp_lvl, tag, "%c [%s] %s: %.*s\n",
                  level_letter(level), time_str, tag, len, data);
}

#define BYTES_PER_LINE 16
void joyinside_log_printf_hex(int level, const void *buf, int len)
{
    if (buf == NULL || len <= 0) {
        return;
    }

    /* Render one hex row per line on a small stack buffer, prefixed like
       normal log lines. */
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
        for (j = 0; j < BYTES_PER_LINE; j++) {
            if (i + j < len) {
                snprintf(outbuf + strlen(outbuf),
                         sizeof(outbuf) - strlen(outbuf),
                         "%c", isprint(b[i + j]) ? b[i + j] : '.');
            } else {
                snprintf(outbuf + strlen(outbuf),
                         sizeof(outbuf) - strlen(outbuf),
                         " ");
            }
        }
        snprintf(outbuf + strlen(outbuf),
                 sizeof(outbuf) - strlen(outbuf),
                 "%c", '|');
        esp_log_write(esp_lvl, TAG, "%s\n", outbuf);
    }
}
