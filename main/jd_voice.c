#include <stdio.h>
#include <string.h>
#include "esp_system.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ws_params.h"
#include "mbedtls/base64.h"
#include "jd_voice_cmd.h"
#include "websocket_client.h"

#include "global_config.h"
#include "jd_voice.h"
static const char *TAG = "audio_file_handler";

#define base64_max_size(bin_len) (4 * ((bin_len + 2) / 3))
#define CMD_MAX_LEN 256
#define MAX_FRAME_SIZE (800)  // 800 per frame

audio_message_t *g_audio_message;

audio_message_t* audio_message_create(int audio_max_len)
{
    audio_message_t *msg = (audio_message_t*)malloc(sizeof(audio_message_t) + base64_max_size(audio_max_len) + CMD_MAX_LEN);
    if (!msg) {
        ESP_LOGE(TAG, "Invalid parameters");
        return NULL;
    }
    msg->buffer = (char *)msg + sizeof(audio_message_t);
    msg->buffer_size = base64_max_size(audio_max_len) + CMD_MAX_LEN;
    msg->buffer_len = 0;
    msg->index = 1;  // 从1开始

    // 生成消息ID
    uuid_generate(msg->mid);
    
    return msg;
}

int audio_message_send(audio_message_t *msg, 
                      const uint8_t *audio_data, size_t data_len) {
    if (!msg || !audio_data || data_len == 0) {
        ESP_LOGE(TAG, "Invalid parameters");
        return -1;
    }
    msg->buffer_len = 0;

    int ret = AUDIO_SEND_JSON_STRING_HEAD(msg->buffer, msg->buffer_size, msg->mid, get_uid(), msg->index++);
    if (ret < 0) {
        ESP_LOGE(TAG, "Failed to create audio send json string head.\n");
        return -1;
    }
    msg->buffer_len += ret;
    size_t base64_len = 0;

    if (mbedtls_base64_encode((unsigned char *)msg->buffer + msg->buffer_len, 
                             msg->buffer_size - msg->buffer_len, 
                             &base64_len, audio_data, data_len) != 0) {
        ESP_LOGE(TAG, "Failed to encode audio data to base64");
        return -1;
    }
    msg->buffer_len += base64_len;

    ret = AUDIO_SEND_JSON_STRING_END(msg->buffer + msg->buffer_len, msg->buffer_size - msg->buffer_len);
    if (ret < 0) {
        ESP_LOGE(TAG, "Failed to append the audio send json end.\n");
        return -1;
    }
    msg->buffer_len += ret;

    // ESP_LOGI(TAG, "Send the voice data(%d): %s", msg->buffer_len, msg->buffer);

    esp_err_t err = websocket_client_send_text((void *)msg->buffer, msg->buffer_len);
    if (err <= 0) {
        ESP_LOGE(TAG, "send audio failed: %d", err);
        return -1;
    } else {
        // ESP_LOGI(TAG, "send audio(%d - %d): %s", msg->index - 1, err, msg->buffer);
    }    
       
    ESP_LOGI(TAG,"Audio message sent successfully: mid=%s, index=%d",
              msg->mid, msg->index - 1);
    return 0;
}

int audio_message_reset(audio_message_t *am)
{
    if (!am) {
        return -1;
    }
    am->buffer_len = 0;
    am->index = 1;  // 从1开始

    // 生成消息ID
    uuid_generate(am->mid);

    return 0;
}

int audio_finish_event_send(audio_message_t *am)
{
    am->buffer_len = 0;
    int ret = AUDIO_EVENT_SEND_FILINSH(am->buffer, am->buffer_size, am->mid, get_uid());
    if (ret < 0) {
        ESP_LOGE(TAG, "Failed to create audio finish message json.\n");
        return -1;
    }
    esp_err_t err = websocket_client_send_text((void *)am->buffer, ret);
    if (err <= 0) {
        ESP_LOGE(TAG, "send audio finish message failed: %d", err);
        return -1;
    }
    audio_message_reset(am);
    return 0;
}

void audio_message_set(void)
{
    g_audio_message = audio_message_create(4000);
    if (!g_audio_message) {
        ESP_LOGE(TAG, "Failed to create audio message");
    }
    return;
}

audio_message_t *audio_message_get(void)
{
    if (g_audio_message == NULL) {
        audio_message_set();
    }
    return g_audio_message;    
}