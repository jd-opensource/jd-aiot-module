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
#include "dev_info.h"
#include "joyinside_err.h"

#include "jwt.h"

#define AUDIO_FRAME_MAX (8*1024)
#define AUDIO_MAX (AUDIO_FRAME_MAX * 3 / 4)

#define AUDIO_FRAME_JSON_HEAD 512
#define JWT_BUFFER_SIZE      256

audio_message_t *audio_message_create(const char *uid) 
{
    //int uid_len = strlen(uid) + 1;
    int uid_len = 0;

    int len = uid_len + sizeof(audio_message_t) + AUDIO_FRAME_MAX + AUDIO_FRAME_JSON_HEAD;
    audio_message_t *msg = (audio_message_t *)heap_caps_malloc(len, MALLOC_CAP_SPIRAM);
    if ( !msg ) {
        joyinside_log_err("OOM at alloc audio message handler(%d).", len);
        return NULL;
    }
    memset(msg, 0x00, len);
    // 生成消息ID
    uuid_generate( msg->mid );
    msg->send_buffer = (char *)msg + sizeof(audio_message_t) + uid_len;
    msg->send_buffer_len = AUDIO_FRAME_MAX + AUDIO_FRAME_JSON_HEAD;
    //joyinside_log_debug("sendbuf: %p", msg->send_buffer);
    return msg;
}

int audio_message_send(void *ctx, audio_message_t *msg, 
                      const uint8_t *audio_data, size_t data_len) {
    //joyinside_log_debug("start send audio(%d).", data_len);
    if (!ctx || !msg || !audio_data || data_len == 0) {
        joyinside_log_err("Invalid parameters, audio_message_send");
        return -1;
    }
    //joyinside_log_debug("sendbuf: %p", msg->send_buffer);
    memset(msg->send_buffer, 0x00, msg->send_buffer_len);
    data_len = data_len > AUDIO_MAX? AUDIO_MAX: data_len;
    //joyinside_log_debug("audio send data len: %d", data_len);
    //printf("uid(%p)(%d): %s\n", msg->uid, strlen(msg->uid), msg->uid);
    size_t json_len = snprintf(msg->send_buffer, msg->send_buffer_len, 
        "{\"mid\":\"%s\",\"contentType\":\"AUDIO\","
        "\"content\":{\"index\":%d,\"audioBase64\":\"", msg->mid, msg->index);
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
    if (msg->index % 100 == 0) {
        joyinside_log_debug("send msg index: %d, audio len: %d", msg->index, json_len);
    }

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

int audio_init_mcp_event_send(void *ctx, audio_message_t *msg)
{
    int ret = 0;
    char dev_token[64] = {0x00}, botid[64] = {0x00};
    ret = get_info_by_key(JOYINSIDE_KV_DEVICETOKEN, dev_token, sizeof(dev_token));
    if (ret == JOYINSIDE_OK) {
        ret = get_info_by_key(JOYINSIDE_KV_JOYINSIDE_BOTID, botid, sizeof(botid));
    } else {
        joyinside_log_info("Not find the device token.");
    }

    if (ret != JOYINSIDE_OK) {
        joyinside_log_info("Not find the botid.");
        return -1;
    } 
    uint8_t *json_str = (uint8_t *)heap_caps_malloc(2048, MALLOC_CAP_SPIRAM);
    if (!json_str) {
        return -1;
    }
    memset(json_str, 0x00, 2048);

    snprintf((char *)json_str, 2048, 
        "{\"mid\":\"%s\",\"contentType\":\"EVENT\","
        "\"content\":{\"eventType\":\"CLIENT_VOICE_CHAT_UPDATE\","
        "\"eventData\":}}",
        msg->mid, global_get_did(), botid, dev_token);
    
    printf("mcp json_str: %s\n", json_str);
    ret = joyinside_ws_write_text(ctx, json_str, strlen((char *)json_str), 100);
    if (ret != 0) {
        heap_caps_free(json_str);
        joyinside_log_err("Failed to send WebSocket message: %d", ret);
        return -1;
    }

    if (json_str)
        heap_caps_free(json_str);
    
    return 0;
}

int audio_init_event_send(void *ctx, audio_message_t *msg)
{

    int ret = 0;
    char *did = global_get_did();
    char dev_token[64] = {0x00}, botid[64] = {0x00};
    ret = get_info_by_key(JOYINSIDE_KV_DEVICETOKEN, dev_token, sizeof(dev_token));
    if (ret == JOYINSIDE_OK) {
        ret = get_info_by_key(JOYINSIDE_KV_JOYINSIDE_BOTID, botid, sizeof(botid));
    } else {
        joyinside_log_info("Not find the device token.");
    }

    if (ret != JOYINSIDE_OK) {
        joyinside_log_info("Not find the botid.");
        return -1;
    }

    uint8_t *json_str = (uint8_t *)heap_caps_malloc(4096, MALLOC_CAP_SPIRAM);
    if (!json_str) {
        joyinside_log_err("OOM at alloc joyinside init event buff(2048)");
        return -1;
    }

    joyinside_log_info("did is: %s", did);

    char jwt_data[JWT_BUFFER_SIZE] = {0};
    ret = xiot_jwt_calculation(did?did:"NULL", dev_token, jwt_data);
    if (ret != 0) {
        heap_caps_free(json_str);
        return -1;
    }

#ifdef USE_OPUS_ENCODE
    #define AUDIO_FOMART "opus"
#else
    #define AUDIO_FOMART "pcm"
#endif
    joyinside_log_info("did222 is: %s", did);
    snprintf((char *)json_str, 4096,
            "{"
                "\"mid\":\"%s\","
                "\"contentType\":\"EVENT\","
                "\"content\":{"
                    "\"eventType\":\"CLIENT_VOICE_CHAT_UPDATE\","
                    "\"eventData\":{"
                        "\"audio\":{"
                            "\"output\":{\"codec\":\"opus\",\"frameSizeMs\":\"60\",\"sampleRate\":\"16000\"},"
                            "\"input\":{\"codec\":\"%s\",\"sampleRate\":\"16000\"}"
                        "},"
                        "\"features\":{"
                            "\"mcp\":{"
                                "\"serverInfo\":{"
                                    "\"label\":\"jd-iot\","
                                    "\"properties\":{\"did\":\"%s\",\"botId\":\"%s\",\"deviceToken\":\"Bearer %s\"}"
                                "}"
                            "}"
                        "}"
                    "}"
                "}"
            "}",
            msg->mid, AUDIO_FOMART, did?did:"", botid, jwt_data);
    printf("Init json_str: %s\n", json_str);
    ret = joyinside_ws_write_text(ctx, json_str, strlen((char *)json_str), 100);
    if (ret != 0) {
        heap_caps_free(json_str);
        joyinside_log_err("Failed to send WebSocket message: %d", ret);
        return -1;
    }

    heap_caps_free(json_str);
    return 0;
}

int audio_ping_send(void *ctx, audio_message_t *msg)
{
    uint8_t *json_str = (uint8_t *)heap_caps_malloc(1024, MALLOC_CAP_SPIRAM);
    if (!json_str) {
        return -1;
    }
    snprintf((char *)json_str, 1024, 
        "{\"mid\":\"%s\",\"contentType\":\"PING\"}", 
        msg->mid);

    int ret = joyinside_ws_write_text(ctx, json_str, strlen((char *)json_str), 100);
    if (ret < 0) {
        //free(json_str);
        joyinside_log_err("Failed to send WebSocket message: %d", ret);
        ret = -1;
    } else {
        ret = 0;
    }
    heap_caps_free(json_str);
    return ret;
}

int audio_finish_event_send(void *ctx, audio_message_t *msg)
{
    uint8_t *json_str = (uint8_t *)heap_caps_malloc(1024, MALLOC_CAP_SPIRAM);
    if (!json_str) {
        return -1;
    }
    snprintf((char *)json_str, 1024,
        "{\"mid\": \"%s\",\"contentType\": \"EVENT\","
        "\"content\": {\"eventType\": \"CLIENT_AUDIO_FINISH\"}}", 
        msg->mid);

    int ret = joyinside_ws_write_text(ctx, json_str, strlen((char *)json_str), 100);
    if (ret != 0) {
        heap_caps_free(json_str);
        joyinside_log_err("Failed to send WebSocket message: %d", ret);
        return -1;
    }
    heap_caps_free(json_str);
    return 0;
}

int audio_interrupt_send(void *ctx, audio_message_t *msg)
{
    uint8_t *json_str = (uint8_t *)heap_caps_malloc(1024, MALLOC_CAP_SPIRAM);
    if (!json_str) {
        return -1;
    }
        
    snprintf((char *)json_str, 1024,
                "{\"mid\":\"%s\",\"contentType\":\"EVENT\","
                    "\"content\":{\"eventType\":\"CLIENT_INTERRUPT\"}}", msg->mid);
    printf("interrup message: %s\n", json_str);
    int ret = joyinside_ws_write_text(ctx, json_str, strlen((char *)json_str), 100);
    if (ret != 0) {
        heap_caps_free(json_str);
        joyinside_log_err("Failed to send WebSocket message: %d", ret);
        return -1;
    }
    heap_caps_free(json_str);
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