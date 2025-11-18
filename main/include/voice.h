#ifndef __VOICE_H__
#define __VOICE_H__

#include <stdint.h>
#include <ctype.h>

#define RING_BUF_SIZE                   16000
#define TOTAL_SAMPLES                   500
#define VOICE_GATT_DATA_LEN             200

#define VOICE_GATT_END_DATA             "audio finish"
#define VOICE_GATT_END_DATA_LEN         12


#define CLIENT_VOICE_CHAT_UPDATE_FIRST_JSON_STRING(buf, mid, uid, did, homeid, pin, botid, deviceToken) \
    snprintf(buf, sizeof(buf), "{\"mid\":\"%s\",\"contentType\":\"EVENT\",\"uid\":\"%s\",\"content\":{\"eventType\":\"CLIENT_VOICE_CHAT_UPDATE\",\"eventData\":{\"features\":{\"mcp\":{\"serverInfo\":{\"label\":\"jd-iot\",\"properties\":{\"did\":\"%s\",\"homeId\":\"%s\",\"pin\":\"%s\",\"botId\":\"%s\",\"deviceToken\":\"%s\"}}}}}}}", mid, uid?uid:"", did?did:"", homeid?homeid:"", pin?pin:"", botid?botid:"", deviceToken?deviceToken:"")

#define AUDIO_EVENT_SEND_FILINSH(buf, len, mid, uid) \
    snprintf(buf, len, "{\"mid\": \"%s\",\"contentType\":\"EVENT\",\"uid\": \"%s\",\"content\":{\"eventType\":\"CLIENT_AUDIO_FINISH\"}}", mid, uid?uid:"");

#define AUDIO_SEND_JSON_STRING_HEAD(buf, len, mid, uid, index) \
    snprintf(buf, len, "{\"mid\":\"%s\",\"contentType\":\"AUDIO\",\"uid\":\"%s\",\"content\":{\"index\":%d,\"audioBase64\":\"", mid, uid?uid:"", index);

#define AUDIO_SEND_JSON_STRING_END(buf, len) \
    snprintf(buf, len, "%s", "\"}}");

#define AUDIO_SEND_ADPCM_JSON_STRING(buf, len, mid, uid, index, audio_format, data) \
    snprintf(buf, len, "{\"mid\": \"%s\",\"contentType\": \"AUDIO\",\"uid\": \"%s\",\"content\": {\"index\": %d,\"audioFormat\": \"%s\",\"audioBase64\":[%s]}}", mid, uid?uid:"", index, audio_format?audio_format:"", data);


#define XIOT_START_TRANSMISSION(buf, len, id, sessionid, host, path, uri_params, access_sign) \
    snprintf(buf, len, "{\"iq\": {\"id\": \"%s\",\"type\": \"query\",\"method\": \"urn:xiot:start-transmission\",\"content\": {\"sessionId\": \"%s\",\"target\": {\"ws\": {\"host\": \"%s\",\"path\": \"%s\"}},\"params\": \"%s\",\"keepalive\": 5,\"headers\": {\"Authorization\": \"Bearer %s\"}}}}", id, sessionid, host, path, uri_params, access_sign);
#define XIOT_TRANSMIT_HEAD(buf, len, sessionid) \
    snprintf(buf, len, "{\"iq\": {\"id\": \"112\",\"type\": \"query\",\"method\": \"urn:xiot:transmit\",\"content\": {\"sessionId\": \"%s\",\"data\": \"", sessionid);

#define XIOT_TRANSMIT_END(buf, len) \
    snprintf(buf, len, "%s", "\"}}}");

#define XIOT_TRANSMIT(buf, len, id, sessionid, data) \
    snprintf(buf, len, "{\"iq\": {\"id\": \"%s\",\"type\": \"query\",\"method\": \"urn:xiot:transmit\",\"content\": {\"sessionId\": \"%s\",\"data\": \"%s\"}}}", id, sessionid, data?data:"");

#define XIOT_TRANSMIT_MESSAGE(buf, len, id, did, sessionid, data) \
    snprintf(buf, len, "{\"message\": {\"id\": \"%s\",\"topic\": \"urn:xiot:transmission\",\"type\": \"transmit\",\"payload\": {\"did\": \"%s\",\"sessionId\": \"%s\",\"data\": \"%s\"}}}", id, did, sessionid, data?data:"");

#define XIOT_STOP_TRANSMISSION(buf, len, id, sessionid) \
    snprintf(buf, len, "{\"iq\": {\"id\": \"%s\",\"type\": \"query\",\"method\": \"urn:xiot:stop-transmission\",\"content\": {\"sessionId\": \"%s\"}}}", id, sessionid);



typedef enum {
    VOICE_GATT_BIND_REQUEST = 1,
    VOICE_GATT_BING_RESPONSE,
    VOICE_GATT_DATA_REPORT,
    VOICE_GATT_END_REPORT
} voice_notify_type_t;

typedef struct {
    uint16_t len;
    voice_notify_type_t type;
    uint8_t *data;
} voice_notify_prop_t;

void voice_notify_handler(uint16_t conn_handle, uint16_t char_handle, 
                                    const uint8_t *data, uint16_t len);

void audio_consumer_task(void *pv_parameters);

void voice_process_handler(void);


typedef struct {
    char mid[37];          // 消息唯一标识符 (UUID_STRING_LEN+1)
    char *buffer;          // Base64编码的音频数据
    int buffer_size;
    int buffer_len;
    int index;            // 音频片段序号
} audio_message_t;

int voice_start_transmission(void);

int voice_stop_transmission(void);

int voice_transmit_send(const char *data, size_t data_len);

void voice_send_first_config();

audio_message_t* audio_message_create(int audio_max_len);

int audio_message_send(audio_message_t *msg, const uint8_t *audio_data, size_t data_len);

int audio_finish_event_package(audio_message_t *am);

int audio_message_reset(audio_message_t *am);

void audio_message_set(void);

audio_message_t *audio_message_get(void);


void audio_task_start(void);

void audio_start_error(void);

int ai_voice_config_analysis(const char *config_str);

#endif