#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <mbedtls/base64.h>

#include "esp_heap_caps.h"

#include "audio_message.h"

#include "joyinside_websocket.h"

#include "joyinside_log.h"

#include "audio_message.h"

#define AUDIO_FRAME_MAX (8*1024)
#define AUDIO_MAX (AUDIO_FRAME_MAX * 3 / 4)

#define AUDIO_FRAME_JSON_HEAD 512

audio_message_t *audio_message_create(const char *uid) 
{
    if ( !uid ) {
        joyinside_log_err("Invalid parameters");
        return NULL;
    }
    int uid_len = strlen(uid) + 1;

    int len = uid_len + sizeof(audio_message_t) + AUDIO_FRAME_MAX + AUDIO_FRAME_JSON_HEAD;
    audio_message_t *msg = (audio_message_t *)heap_caps_malloc(len, MALLOC_CAP_SPIRAM);
    if ( !msg ) {
        joyinside_log_err("OOM at alloc audio message handler(%d).", len);
        return NULL;
    }
    memset(msg, 0x00, len);
    // 生成消息ID
    uuid_generate( msg->mid );

     // 复制用户ID
    msg->uid = (char *)msg + sizeof(audio_message_t);   
    strncpy(msg->uid, uid, strlen(uid));
    joyinside_log_debug("uid(%p): %s", msg->uid, msg->uid);

    msg->send_buffer = (char *)msg + sizeof(audio_message_t) + uid_len;
    msg->send_buffer_len = AUDIO_FRAME_MAX + AUDIO_FRAME_JSON_HEAD;
    //joyinside_log_debug("sendbuf: %p", msg->send_buffer);
    return msg;
}

int audio_message_send(void *ctx, audio_message_t *msg, 
                      const uint8_t *audio_data, size_t data_len) {
    //joyinside_log_debug("start send audio(%d).", data_len);
    if (!ctx || !msg || !audio_data || data_len == 0) {
        joyinside_log_err("Invalid parameters");
        return -1;
    }
    //joyinside_log_debug("sendbuf: %p", msg->send_buffer);
    memset(msg->send_buffer, 0x00, msg->send_buffer_len);
    data_len = data_len > AUDIO_MAX? AUDIO_MAX: data_len;
    //joyinside_log_debug("audio send data len: %d", data_len);
    //printf("uid(%p)(%d): %s\n", msg->uid, strlen(msg->uid), msg->uid);
    size_t json_len = snprintf(msg->send_buffer, msg->send_buffer_len, 
        "{\"mid\":\"%s\",\"contentType\":\"AUDIO\",\"uid\":\"%s\","
        "\"content\":{\"index\":%d,\"audioBase64\":\"", msg->mid, msg->uid, msg->index);
    //printf("json(%d): %s\n", json_len, msg->send_buffer);
    // Base64编码音频数据
    size_t olen = 0;
    if (mbedtls_base64_encode((unsigned char*)msg->send_buffer + json_len, 
                                msg->send_buffer_len - json_len - 1, 
                                &olen, audio_data, data_len) != 0) {
        joyinside_log_err("Failed to encode audio data to base64");
        return -1;
    }
    json_len = strlen(msg->send_buffer);
    json_len += snprintf(msg->send_buffer + json_len, msg->send_buffer_len - json_len - 1, "%s", "\"}}");
   
    msg->index ++;
    joyinside_log_debug("send msg index: %d, audio len: %d", msg->index, json_len);
    //printf("audio send(%d): %s\n", json_len, msg->send_buffer);
    if (joyinside_ws_write_text(ctx, (uint8_t *)msg->send_buffer, json_len, 200) != 0 ) {
        joyinside_log_err("joyinside_ws_write_text err.\n");
        return -1;
    }
    /*
    joyinside_log_debug("Audio message sent successfully: mid=%s, index=%d, len %d", 
              msg->mid, msg->index - 1, json_len);
    */
    //joyinside_log_debug("send audio(%d) end.", data_len);
    return 0;
}

int audio_init_event_send(void *ctx, audio_message_t *msg)
{
    uint8_t *json_str = (uint8_t *)malloc(2048);
    if (!json_str) {
        return -1;
    }
    #define AUDIO_FOMART "pcm"
#ifdef USE_OPUS_ENCODE
    #undef AUDIO_FOMART
    #define AUDIO_FOMART "opus"
#endif
    snprintf((char *)json_str, 2048,
            "{\"mid\":\"%s\",\"contentType\":\"EVENT\",\"uid\": \"%s\","
            "\"content\":{\"eventType\":\"CLIENT_VOICE_CHAT_UPDATE\","
            "\"eventData\":{\"audio\":{\"output\":{\"codec\":\"opus\",\"frameSizeMs\":\"40\",\"sampleRate\":\"16000\"},"
            "\"input\":{\"codec\":\"%s\",\"sampleRate\":\"16000\"}"
            "}}}}",
            msg->mid, msg->uid, AUDIO_FOMART);
    printf("Init json_str: %s\n", json_str);
    int ret = joyinside_ws_write_text(ctx, json_str, strlen((char *)json_str), 100);
    if (ret != 0) {
        free(json_str);
        joyinside_log_err("Failed to send WebSocket message: %d", ret);
        return -1;
    }
    free(json_str);
    return 0;
}

int audio_ping_send(void *ctx, audio_message_t *msg)
{
    uint8_t *json_str = (uint8_t *)malloc(1024);
    if (!json_str) {
        return -1;
    }
    snprintf((char *)json_str, 1024, 
        "{\"mid\":\"%s\",\"contentType\":\"PING\",\"uid\":\"%s\"}", 
        msg->mid, msg->uid);

    int ret = joyinside_ws_write_text(ctx, json_str, strlen((char *)json_str), 100);
    if (ret < 0) {
        //free(json_str);
        joyinside_log_err("Failed to send WebSocket message: %d", ret);
        ret = -1;
    } else {
        ret = 0;
    }
    free(json_str);
    return ret;
}

int audio_finish_event_send(void *ctx, audio_message_t *msg)
{
    uint8_t *json_str = (uint8_t *)malloc(1024);
    if (!json_str) {
        return -1;
    }
    snprintf((char *)json_str, 1024,
        "{\"mid\": \"%s\",\"contentType\": \"EVENT\",\"uid\": \"%s\","
        "\"content\": {\"eventType\": \"CLIENT_AUDIO_FINISH\"}}", 
        msg->mid, msg->uid);

    int ret = joyinside_ws_write_text(ctx, json_str, strlen((char *)json_str), 100);
    if (ret != 0) {
        free(json_str);
        joyinside_log_err("Failed to send WebSocket message: %d", ret);
        return -1;
    }
    free(json_str);
    return 0;
}

void audio_message_reset(audio_message_t *msg)
{
    msg->index = 0;
    uuid_generate(msg->mid);
}

void audio_message_free(audio_message_t *msg) {
    if (msg) {
        heap_caps_free(msg);
    }
}