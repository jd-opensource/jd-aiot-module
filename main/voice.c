#include <string.h>
#include "mbedtls/base64.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "ring_buf.h"
#include "voice.h"
#include "hal_log.h"
#include "xcp_client.h"

#include "ws_params.h"
#include "global.h"
#include "cloud.h"
#include "event_definitions.h"


typedef struct {
    char host[32];
    char path[32];
    char vendorid[10];
    char appid[10];
    char secretkey[40];
    char accesskey[40];
} ai_voice_config_t;

ring_buffer_handle_t ringbuffer;

static ai_voice_config_t ai_config = {0};

bool xcp_transmit_is_start = false;

static char* escape_json_string(const char* input);

int ai_voice_config_analysis(const char *config_str)
{
    if (config_str == NULL) {
        hal_log_err("Failed to parse JSON: config_str is NULL");
        // event_manager_post_event(APP_EVENT_TIME_INIT_SUCCEED, NULL, 0, portMAX_DELAY);
        return -1;
    }
    cJSON *config = cJSON_Parse(config_str);
    if (config == NULL || !cJSON_IsObject(config)) {
        hal_log_err("Failed to parse JSON");
        return -1;
    }
    cJSON *url = cJSON_GetObjectItem(config, "url");
    if (url == NULL || !cJSON_IsString(url)) {
        hal_log_err("Failed to parse JSON: url is not a string");
        goto exit;
    }
    const char *url_str = cJSON_GetStringValue(url);
    hal_log_debug("url: %s", url_str);

    cJSON *path = cJSON_GetObjectItem(config, "path");
    if (path == NULL || !cJSON_IsString(path)) {
        hal_log_err("Failed to parse JSON: path is not a string");
        goto exit;
    }
    const char *path_str = cJSON_GetStringValue(path);
    hal_log_debug("path: %s", path_str);

    cJSON *vendorId = cJSON_GetObjectItem(config, "vendorId");
    if (vendorId == NULL || !cJSON_IsString(vendorId)) {
        hal_log_err("Failed to parse JSON: vendorId is not a string");
        goto exit;
    }
    const char *vendorid_str = cJSON_GetStringValue(vendorId);
    hal_log_debug( "vendorId: %s", vendorid_str);

    cJSON *appId = cJSON_GetObjectItem(config, "appId");
    if (appId == NULL || !cJSON_IsString(appId)) {
        hal_log_err( "Failed to parse JSON: appId is not a string");
        goto exit;
    }
    const char *appid_str = cJSON_GetStringValue(appId);
    hal_log_debug("appId: %s", appid_str);

    cJSON *secretKey = cJSON_GetObjectItem(config, "secretKey");
    if (secretKey == NULL || !cJSON_IsString(secretKey)) {
        hal_log_err("Failed to parse JSON: secretKey is not a string");
        goto exit;
    }
    const char *secretkey_str = cJSON_GetStringValue(secretKey);
    hal_log_debug("secretKey: %s", secretkey_str);

    cJSON *accessKey = cJSON_GetObjectItem(config, "accessKey");
    if (secretKey == NULL || !cJSON_IsString(accessKey)) {
        hal_log_err("Failed to parse JSON: accessKey is not a string");
        goto exit;
    }
    const char *accesskey_str = cJSON_GetStringValue(accessKey);
    hal_log_debug("accessKey: %s", accesskey_str);

    
    memcpy(ai_config.host, url_str, strlen(url_str));
    memcpy(ai_config.path, path_str, strlen(path_str));
    memcpy(ai_config.vendorid, vendorid_str, strlen(vendorid_str));
    memcpy(ai_config.appid, appid_str, strlen(appid_str));
    memcpy(ai_config.secretkey, secretkey_str, strlen(secretkey_str));
    memcpy(ai_config.accesskey, accesskey_str, strlen(accesskey_str));

    cJSON_Delete(config);
    return 0;

exit:
    cJSON_Delete(config);
    return -1;
}

void voice_notify_handler(uint16_t conn_handle, uint16_t char_handle, 
                                    const uint8_t *data, uint16_t len)
{
    // hal_log_info("voice notify handler: conn_id = %d, char_handle = %d, len = %d", conn_handle, char_handle, len);

    if (!xcp_transmit_is_start) {
        hal_log_info("voice start_transmission");
        xcp_transmit_is_start = true;
        voice_start_transmission();
        voice_send_first_config();
    }

    voice_notify_prop_t voice_notify_data;
    voice_notify_data.len = data[1] << 8 | data[0];
    voice_notify_data.type = data[2];
    if (voice_notify_data.type == VOICE_GATT_DATA_REPORT) {
        uint8_t voice_adpcm_data[200] = {0};
        memcpy(voice_adpcm_data, data + 3, sizeof(voice_adpcm_data)/sizeof(uint8_t));
        bool ret = ring_buffer_write(ringbuffer, voice_adpcm_data, VOICE_GATT_DATA_LEN);
        if (ret == false) {
            hal_log_err("failed to write to ring buffer Timeout");
        }
    } else if (voice_notify_data.type == VOICE_GATT_END_REPORT) {
        uint8_t *end_data = (uint8_t *)VOICE_GATT_END_DATA;
        bool ret = ring_buffer_write(ringbuffer, end_data, VOICE_GATT_END_DATA_LEN);
        if (ret == false) {
            hal_log_err("Failed to write to ring buffer");
        }
    }
}

#define FRAME_SIZE_MAX      5
void audio_consumer_task(void *pv_parameters)
{
    const size_t process_size = VOICE_GATT_DATA_LEN;
    uint8_t audio_data[process_size];

    audio_message_t *am = audio_message_get();
    if (!am) {
        hal_log_err("Failed to crate audio message struct.");
        goto exit;
    }

    int frame_index = 0;
    char audio_array[1500] = {0};
    int array_pos = 0;

    while (1) {
        int read_len = ring_buffer_read(ringbuffer, audio_data);
        if (read_len <= 0) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        if ((read_len == VOICE_GATT_END_DATA_LEN) && 
            (strncmp((char *)audio_data, VOICE_GATT_END_DATA, VOICE_GATT_END_DATA_LEN) == 0)) {
                hal_log_info("audio_finish_event_send");
                if (xcp_transmit_is_start) {
                    xcp_transmit_is_start = false;
                    // 结束包
                    audio_finish_event_package(am);
                    // 转发结束包
                    voice_stop_transmission();
                }
                continue;
        }

        size_t base64_len = 0;
        size_t audio_data_len = read_len;
        
        unsigned char base64_output[300];
        int ret = mbedtls_base64_encode(base64_output, sizeof(base64_output), &base64_len, audio_data, audio_data_len);
        if (ret != 0) {
            hal_log_err("Base64 encoding failed with error: %d", ret);
            continue;
        }
        base64_output[base64_len] = '\0';

        if (frame_index < FRAME_SIZE_MAX) {
            if (frame_index == 0) {
                memset(audio_array, 0, sizeof(audio_array));
                array_pos = 0;
                array_pos += snprintf(audio_array + array_pos, sizeof(audio_array) - array_pos, "\"%s\"", (char*)base64_output);
            } else {
                array_pos += snprintf(audio_array + array_pos, sizeof(audio_array) - array_pos, ",\"%s\"", (char*)base64_output);
            }
            if (frame_index != FRAME_SIZE_MAX - 1) {
                frame_index ++;
                continue;
            } else {
                frame_index = 0;
            }
        }

        ret = AUDIO_SEND_ADPCM_JSON_STRING(am->buffer, am->buffer_size, am->mid, global_did_get(), am->index++, "adpcm", audio_array);
        if (ret < 0) {
            hal_log_err("Failed to create audio send pcm json string");
            goto exit;
        }
        am->buffer_len += ret;

        char *escaped_data = escape_json_string(am->buffer);
        if (!escaped_data) {
            goto exit;
        }
        voice_transmit_send(escaped_data, strlen(escaped_data));
        free(escaped_data);

        hal_log_info("Audio message sent successfully: index= %d", am->index - 1);
    }
exit:
    if (am) {
        free(am);
        am = NULL;
    }
    vTaskDelete(NULL);
}

void voice_process_handler(void)
{
    // 创建环形缓冲区
    ringbuffer = ring_buffer_init(60, VOICE_GATT_DATA_LEN);
    if (ringbuffer == NULL) {
        hal_log_err("Failed to create ring buffer");
        return;
    }

    xTaskCreate(audio_consumer_task, "audio_consumer_task", 1024 * 5, NULL, 10, NULL);
}

/*****
 * 语音转发
 */


#define base64_max_size(bin_len) (4 * ((bin_len + 2) / 3))
#define CMD_MAX_LEN 256
#define MAX_FRAME_SIZE (800)


char session_id[UUID_STRING_LEN +1];
int voice_start_transmission(void)
{
    if (!global_botid_get()) {
        return -1;
    }
    ws_auth_config ws_auth_conf = {
        .accessKeyID = ai_config.accesskey,
        .accessKeySecret = ai_config.secretkey,
        .version = "V2",
        .botid = global_botid_get()
    };
    char access_sign[33] = {0};
    char *uri_params = ws_generate_auth_params(&ws_auth_conf, access_sign);
    if (!uri_params) {
        hal_log_err("Generate WebSocket params error");
        return -1;
    }

    char *buff = (char *)malloc(1024);
    uuid_generate(session_id);

    char id[21];
    xcp_client_get_packet_id(get_xcp_client_ctx(), id);

    int ret = XIOT_START_TRANSMISSION(buff, 1024, id, session_id, ai_config.host, ai_config.path, uri_params, access_sign);
    hal_log_info("Start transmission: %s", buff);
    free(uri_params);
    ret = xcp_client_send_raw(get_xcp_client_ctx(), (const uint8_t *)buff, strlen(buff));
    free(buff);
    return ret;
}

int voice_stop_transmission(void)
{
    int len = 200;
    char buff[200];
    char id[21];
    xcp_client_get_packet_id(get_xcp_client_ctx(), id);
    int ret = XIOT_STOP_TRANSMISSION(buff, len, id, session_id);
    hal_log_info("%s", buff);
    ret = xcp_client_send_raw(get_xcp_client_ctx(), (const uint8_t *)buff, strlen(buff));
    return ret;
}

static char* escape_json_string(const char* input) 
{
    size_t len = strlen(input);
    // 计算转义后需要的空间（最坏情况：每个字符都需要转义）
    size_t escaped_len = len * 2 + 1;
    char* escaped = malloc(escaped_len);
    if (!escaped) return NULL;
    
    size_t j = 0;
    for (size_t i = 0; i < len; i++) {
        switch (input[i]) {
            case '"': 
                escaped[j++] = '\\';
                escaped[j++] = '"';
                break;
            case '\\': 
                escaped[j++] = '\\';
                escaped[j++] = '\\';
                break;
            case '\b': 
                escaped[j++] = '\\';
                escaped[j++] = 'b';
                break;
            case '\f': 
                escaped[j++] = '\\';
                escaped[j++] = 'f';
                break;
            case '\n': 
                escaped[j++] = '\\';
                escaped[j++] = 'n';
                break;
            case '\r': 
                escaped[j++] = '\\';
                escaped[j++] = 'r';
                break;
            case '\t': 
                escaped[j++] = '\\';
                escaped[j++] = 't';
                break;
            default:
                escaped[j++] = input[i];
                break;
        }
    }
    escaped[j] = '\0';
    return escaped;
}

/**
 * @brief 
 * 
 * @param data 
 * @param data_len 
 * @return int 
 */
int voice_transmit_send(const char *data, size_t data_len)
{
    if (!data || data_len == 0) {
        hal_log_err("Invalid patameters");
        return -1;
    }

    int buff_size = data_len + CMD_MAX_LEN;
    char *buff = (char *)malloc(buff_size);
    if (!buff) {
        hal_log_err("Malloc failed");
        return -1;
    }
    memset(buff, 0, buff_size);

    char id[21];
    xcp_client_get_packet_id(get_xcp_client_ctx(), id);
    // int ret = XIOT_TRANSMIT(buff, buff_size, id, session_id, data);
    int ret = XIOT_TRANSMIT_MESSAGE(buff, buff_size, id, global_did_get(), session_id, data);
    if (ret < 0) {
        hal_log_err("Failed to create audio send json string head.\n");
        free(buff);
        return -1;
    }

    ret = xcp_client_send_raw(get_xcp_client_ctx(), (const uint8_t *)buff, strlen(buff));
    // hal_log_warn("%s", buff);
    free(buff);
    return ret;
}

#include "config_login.h"
void voice_send_first_config()
{
    // char buff[1024] = {0x00};
    char *escaped_data = NULL;
    char *buff = (char *)malloc(1024);
    memset(buff, 0, 1024);
    char mid[UUID_STRING_LEN +1];
    uuid_generate(mid);

    char device_token[300] = {0};
    char jwt_string[256] = {0};
    int ret = jwt_calculation(global_did_get(), global_device_token_get(), jwt_string);
    if (ret != 0) {
        hal_log_err("jwt device_token calculation failed");
        goto voice_config_end;
    }

    snprintf(device_token, sizeof(device_token), "Bearer %s", jwt_string);
    // CLIENT_VOICE_CHAT_UPDATE_FIRST_JSON_STRING(buff, mid, global_did_get(), global_did_get(), NULL, NULL, global_botid_get(), global_device_token_get());
    CLIENT_VOICE_CHAT_UPDATE_FIRST_JSON_STRING(buff, 1024, mid, global_did_get(), global_did_get(), NULL, NULL, global_botid_get(), device_token);

    escaped_data = escape_json_string(buff);
    if (!escaped_data) {
        goto voice_config_end;
    }

    voice_transmit_send(escaped_data, strlen(escaped_data));
voice_config_end:
    if (escaped_data) {
        free(escaped_data);
    }
    
    if (buff) {
        free(buff);
    }

    return;
}

audio_message_t *g_audio_message;
audio_message_t* audio_message_create(int audio_max_len)
{
    audio_message_t *msg = (audio_message_t*)malloc(sizeof(audio_message_t) + base64_max_size(audio_max_len) + CMD_MAX_LEN);
    if (!msg) {
        hal_log_err("Invalid parameters");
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

int audio_message_send(audio_message_t *msg, const uint8_t *audio_data, size_t data_len)
{
    if (!msg || !audio_data || data_len == 0) {
        hal_log_err("Invaliad parameters");
        return -1;
    }
    msg->buffer_len = 0;

    int ret = AUDIO_SEND_JSON_STRING_HEAD(msg->buffer, msg->buffer_size, msg->mid, global_did_get(), msg->index++);
    if (ret < 0) {
        hal_log_err("Failed to create audio send json string head.");
        return -1;
    }
    msg->buffer_len += ret;
    size_t base64_len = 0;

    if (mbedtls_base64_encode((unsigned char *)msg->buffer + msg->buffer_len,
                            msg->buffer_size - msg->buffer_len,
                            &base64_len, audio_data, data_len) != 0) {
        hal_log_err("Failed to encode audio data to base64");
        return -1;
    }
    msg->buffer_len += base64_len;

    ret = AUDIO_SEND_JSON_STRING_END(msg->buffer + msg->buffer_len, msg->buffer_size - msg->buffer_len);
    if (ret < 0) {
        hal_log_err("Failed to append the audio send json end.\n");
        return -1;
    }
    msg->buffer_len += ret;


    // if 0
    // size_t base64_len = 0;
    // size_t audio_data_len = data_len;
    
    // unsigned char base64_output[2000] = {0};
    // int ret = mbedtls_base64_encode(base64_output, sizeof(base64_output), &base64_len, audio_data, audio_data_len);
    // if (ret != 0) {
    //     hal_log_err("Base64 encoding failed with error: %d", ret);
    // }
    // base64_output[base64_len] = '\0';
    // msg->buffer_len += base64_len;

    // ret = AUDIO_SEND_ADPCM_JSON_STRING(msg->buffer, msg->buffer_size, msg->mid, global_did_get(), msg->index++, "pcm", (char *)base64_output);

    char *escaped_data = escape_json_string(msg->buffer);
    if (!escaped_data) {
        return -1;
    }

    voice_transmit_send(escaped_data, strlen(escaped_data));
    free(escaped_data);

    hal_log_info("Audio message sent successfully: index=%d", msg->index - 1);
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

int audio_finish_event_package(audio_message_t *am)
{
    am->buffer_len = 0;

    int ret = AUDIO_EVENT_SEND_FILINSH(am->buffer, am->buffer_size, am->mid, global_did_get());
    if (ret < 0) {
        hal_log_err("Failed to create audio finish message json.");
        return -1;
    }

    am->buffer_len += ret;
    char *escaped_data = escape_json_string(am->buffer);
    if (!escaped_data) {
        return -1;
    }

    voice_transmit_send(escaped_data, strlen(escaped_data));
    free(escaped_data);
    
    audio_message_reset(am);
    return 0;
}

void audio_message_set(void)
{
    g_audio_message = audio_message_create(3000);
    if (!g_audio_message) {
        hal_log_err("Failed to create audio message");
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
void audio_start_error(void)
{
    if (xcp_transmit_is_start) {
        xcp_transmit_is_start = false;
        voice_stop_transmission();
    }
}


