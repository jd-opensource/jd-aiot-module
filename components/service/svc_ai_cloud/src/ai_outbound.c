/*
 * ai_outbound.c — outbound AI dialog session messages. See ai_outbound.h.
 *
 * Clean-room port of audio_init_event_send / audio_interrupt_send
 * (temp_code/main/joyinside_ai_cloud/audio_message.c). Frames go out through the
 * ai_ws_client send contract (internally serialised — no send lock here). The
 * session mid is a 32-hex-char token from esp_random, minted per session_begin.
 */

#include "ai_outbound.h"

#include <stdio.h>
#include <string.h>

#include "joyinside_log.h"
#include "esp_random.h"

#include "app_mem.h"
#include "joyinside_time.h"   /* joyinside_timestamp_ms_str: AUDIO_BOOK events require the "t" field */
#include "joyinside_jwt.h"    /* joyinside_jwt_hs256: deviceToken JWT for the session init */
#include "svc_dev_info.h"     /* did / botid / device_token KV */
#include "ai_ws_client.h"

static const char *TAG = "ai_outbound";

#define AI_OUTBOUND_JSON_MAX   (4 * 1024)
#define AI_OUTBOUND_MID_LEN    32          /* 16 random bytes -> 32 hex chars */

/* Written once per session_begin (event-pump/wake task); read by send_interrupt
   and by the book keepalive worker (ai_book's book_ping_task) via
   ai_outbound_book_ping. mid_generate always writes all 32 chars + NUL, so a
   concurrent book_ping read during a mid rotation can at worst see a spliced
   mid (one rejected ping, self-healing) — never an out-of-bounds read. */
static char s_mid[AI_OUTBOUND_MID_LEN + 1];

static void mid_generate(void)
{
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < AI_OUTBOUND_MID_LEN / 2; i++) {
        uint8_t b = (uint8_t)(esp_random() & 0xFF);
        s_mid[i * 2]     = hex[b >> 4];
        s_mid[i * 2 + 1] = hex[b & 0x0F];
    }
    s_mid[AI_OUTBOUND_MID_LEN] = '\0';
}

esp_err_t ai_outbound_session_begin(void)
{
    mid_generate();

    char *json = (char *)app_mem_alloc_psram(AI_OUTBOUND_JSON_MAX);
    if (!json) {
        joyinside_log_err(TAG, "OOM allocating %d B init json", AI_OUTBOUND_JSON_MAX);
        return ESP_ERR_NO_MEM;
    }

    /* Build the MCP/deviceToken block the JD voiceCall cloud requires to open the
       dialog session (without it the cloud never returns SERVER_VOICE_CHAT_UPDATED,
       so the uplink gate never opens). The device token is derived by the xiot
       control link (iot_msg on get-access-key) and may not be in KV yet on the
       first turn right after provisioning — in that case fall back to the
       audio-only init and self-heal on the next wake once the token lands. */
    char did[64] = {0};
    char botid[64] = {0};
    char dev_token[64] = {0};
    char jwt[JOYINSIDE_JWT_BUFFER_SIZE] = {0};
    char *features = (char *)app_mem_alloc_psram(AI_OUTBOUND_JSON_MAX);
    if (!features) {
        joyinside_log_err(TAG, "OOM allocating features buf");
        app_mem_free(json);
        return ESP_ERR_NO_MEM;
    }
    features[0] = '\0';

    if (dev_info_get(KV_DEV_DID, did, sizeof(did)) == ESP_OK && did[0] &&
        dev_info_get(KV_JOYINSIDE_BOTID, botid, sizeof(botid)) == ESP_OK && botid[0] &&
        dev_info_get(KV_JOYINSIDE_DEVICETOKEN, dev_token, sizeof(dev_token)) == ESP_OK && dev_token[0] &&
        joyinside_jwt_hs256(did, dev_token, jwt, sizeof(jwt)) == 0) {
        snprintf(features, AI_OUTBOUND_JSON_MAX,
            ",\"features\":{"
                "\"mcp\":{"
                    "\"serverInfo\":{"
                        "\"label\":\"jd-iot\","
                        "\"properties\":{\"did\":\"%s\",\"botId\":\"%s\",\"deviceToken\":\"Bearer %s\"}"
                    "}"
                "}"
            "}",
            did, botid, jwt);
    } else {
        joyinside_log_warn(TAG, "device_token/botid/did not ready; sending audio-only init (no deviceToken)");
    }

    int len = snprintf(json, AI_OUTBOUND_JSON_MAX,
        "{"
            "\"mid\":\"%s\","
            "\"contentType\":\"EVENT\","
            "\"content\":{"
                "\"eventType\":\"CLIENT_VOICE_CHAT_UPDATE\","
                "\"eventData\":{"
                    "\"audio\":{"
                        "\"binary\":true,"
                        "\"output\":{\"codec\":\"mp3\",\"frameSizeMs\":\"20\",\"sampleRate\":\"16000\",\"enableOpusCbr\":true},"
                        "\"input\":{\"codec\":\"opus\",\"sampleRate\":\"16000\"}"
                    "}"
                    "%s"
                "}"
            "}"
        "}",
        s_mid, features);

    app_mem_free(features);

    esp_err_t err = ESP_FAIL;
    if (len > 0 && len < AI_OUTBOUND_JSON_MAX) {
        err = ai_ws_client_send_text(json, len);
        if (err != ESP_OK) {
            joyinside_log_err(TAG, "CLIENT_VOICE_CHAT_UPDATE send failed: %s", esp_err_to_name(err));
        } else {
            joyinside_log_info(TAG, "Session begin: mid=%s init sent", s_mid);
        }
    } else {
        joyinside_log_err(TAG, "init json truncated (len=%d)", len);
    }

    app_mem_free(json);
    return err;
}

esp_err_t ai_outbound_send_interrupt(void)
{
    char json[128];
    int len = snprintf(json, sizeof(json),
        "{\"mid\":\"%s\",\"contentType\":\"EVENT\","
            "\"content\":{\"eventType\":\"CLIENT_INTERRUPT\"}}",
        s_mid);
    if (len <= 0 || len >= (int)sizeof(json)) {
        joyinside_log_err(TAG, "interrupt json truncated (len=%d)", len);
        return ESP_FAIL;
    }
    esp_err_t err = ai_ws_client_send_text(json, len);
    if (err != ESP_OK) {
        joyinside_log_warn(TAG, "CLIENT_INTERRUPT send failed: %s", esp_err_to_name(err));
    }
    return err;
}

esp_err_t ai_outbound_text_to_speech(const char *text)
{
    if (!text) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_mid[0] == '\0') {
        joyinside_log_warn(TAG, "text_to_speech with no session mid, drop");
        return ESP_ERR_INVALID_STATE;
    }
    /* text 来自云端 TEXT2SPEECH, 理论上是 TTS 短文本但 wire 上 len 是 uint16,
       无上限会按 strlen(text) 分配大 PSRAM 块。封顶 4 KB(远超任何合理 TTS 句),
       超长视为非法输入拒绝, 避免单条 text 耗尽 PSRAM。 */
    size_t text_len = strlen(text);
    if (text_len > 4096) {
        joyinside_log_warn(TAG, "text_to_speech too long (%u B), drop", (unsigned)text_len);
        return ESP_ERR_INVALID_ARG;
    }
    size_t cap = 256 + text_len;
    char *json = (char *)app_mem_alloc_psram(cap);
    if (!json) {
        joyinside_log_err(TAG, "OOM allocating %u B text-to-speech json", (unsigned)cap);
        return ESP_ERR_NO_MEM;
    }
    int len = snprintf(json, cap,
        "{\"mid\":\"%s\",\"contentType\":\"EVENT\","
            "\"content\":{\"eventType\":\"CLIENT_INPUT_TEXT_TO_SPEECH\","
            "\"eventData\":{\"text\":\"%s\"}}}",
        s_mid, text);
    esp_err_t err = ESP_FAIL;
    if (len > 0 && len < (int)cap) {
        err = ai_ws_client_send_text(json, len);
        if (err != ESP_OK) {
            joyinside_log_warn(TAG, "CLIENT_INPUT_TEXT_TO_SPEECH send failed: %s", esp_err_to_name(err));
        }
    } else {
        joyinside_log_err(TAG, "text-to-speech json truncated (len=%d)", len);
    }
    app_mem_free(json);
    return err;
}

/* ── Audiobook up-link events (AUDIO_BOOK) ─────────────────────────────────── */

esp_err_t ai_outbound_book_play(const char *book_id, const char *chapter_id)
{
    if (!book_id || !chapter_id) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_mid[0] == '\0') {
        joyinside_log_warn(TAG, "book_play with no session mid, drop");
        return ESP_ERR_INVALID_STATE;
    }
    char ts[32] = {0};
    joyinside_timestamp_ms_str(ts);
    char json[320];
    int len = snprintf(json, sizeof(json),
        "{\"mid\":\"%s\",\"t\":\"%s\",\"contentType\":\"AUDIO_BOOK\","
            "\"content\":{\"eventType\":\"AUDIO_BOOK_PLAY\","
            "\"eventData\":{\"bookId\":\"%s\",\"chapterId\":\"%s\"}}}",
        s_mid, ts, book_id, chapter_id);
    if (len <= 0 || len >= (int)sizeof(json)) {
        joyinside_log_err(TAG, "book_play json truncated (len=%d)", len);
        return ESP_FAIL;
    }
    esp_err_t err = ai_ws_client_send_text(json, len);
    if (err != ESP_OK) {
        joyinside_log_warn(TAG, "AUDIO_BOOK_PLAY send failed: %s", esp_err_to_name(err));
    }
    return err;
}

esp_err_t ai_outbound_book_stop(const char *book_id, const char *chapter_id, int progress, bool finish)
{
    if (!book_id || !chapter_id) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_mid[0] == '\0') {
        joyinside_log_warn(TAG, "book_stop with no session mid, drop");
        return ESP_ERR_INVALID_STATE;
    }
    char ts[32] = {0};
    joyinside_timestamp_ms_str(ts);
    char json[360];
    int len = snprintf(json, sizeof(json),
        "{\"mid\":\"%s\",\"t\":\"%s\",\"contentType\":\"AUDIO_BOOK\","
            "\"content\":{\"eventType\":\"AUDIO_BOOK_STOP\","
            "\"eventData\":{\"bookId\":\"%s\",\"chapterId\":\"%s\",\"progress\":%d,\"finish\":%s}}}",
        s_mid, ts, book_id, chapter_id, progress, finish ? "true" : "false");
    if (len <= 0 || len >= (int)sizeof(json)) {
        joyinside_log_err(TAG, "book_stop json truncated (len=%d)", len);
        return ESP_FAIL;
    }
    esp_err_t err = ai_ws_client_send_text(json, len);
    if (err != ESP_OK) {
        joyinside_log_warn(TAG, "AUDIO_BOOK_STOP send failed: %s", esp_err_to_name(err));
    }
    return err;
}

esp_err_t ai_outbound_book_ping(void)
{
    if (s_mid[0] == '\0') {
        return ESP_ERR_INVALID_STATE;
    }
    char ts[32] = {0};
    joyinside_timestamp_ms_str(ts);
    /* 32-char mid + 13-char epoch-ms ts + ~94 fixed skeleton ≈ 140 bytes; 128
       truncated it (len >= sizeof → ESP_FAIL every call → keepalive never sent
       → 15s silence timeout ended the session mid-book). 256 matches the legacy
       heap buffer, with headroom. */
    char json[256];
    int len = snprintf(json, sizeof(json),
        "{\"mid\":\"%s\",\"t\":\"%s\",\"contentType\":\"AUDIO_BOOK\","
            "\"content\":{\"eventType\":\"AUDIO_BOOK_PING\",\"eventData\":{}}}",
        s_mid, ts);
    if (len <= 0 || len >= (int)sizeof(json)) {
        return ESP_FAIL;
    }
    return ai_ws_client_send_text(json, len);
}
