

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

#include "esp_heap_caps.h"

#include "mbedtls/base64.h"

//#include "opus.h"

#include "esp_websocket_client.h"
#include "ws_params.h"
#include "joyinside_err.h"
#include "joyinside_log.h"
#include "esp_crt_bundle.h"
#include "ws_connect.h"

#include "audio_message.h"
#include "dev_info.h"

#include "afe.h"
#include "cJSON.h"

//#include "joyinside_player.h"

#include "audio.h"

#include "protocol.h"

#include "joyinside_timer.h"
#include "joyinside_time.h"

#include "opus_encodec_decodec.h"

#ifdef CONFIG_USE_US673_UART_CODEC
#include "cias_uart_codec.h"
#endif

#define JOYINSDIE_CONNECT_TIMEOUT_MS (5*1000)

#define WS_FRAME_MAX (16*1024)

#define AUDIO_SEND_EVENT_ID (0x01 << 0)

#define AUDIO_NOT_TALK_DEFAULT_TIMEOUT (15*1000)

struct joyinside {
    joyinside_cloud_status_cb status_cb;
    void *user_ptr;
    int status;
    int disconnect_notify;

    audio_message_t *msg;

    esp_websocket_client_handle_t client;
    int is_connected;
    char *text_data;
    int text_data_len;

    char botid[64];
    char accesskey_id[64];
    char accesskey_secert[64];
    char device_token[64];

    EventGroupHandle_t event;

    TaskHandle_t send_task_hander;
    StaticTask_t *send_tcb;
    StackType_t *send_stack;

    int running;

    joyinside_timer_t *disconnect_timer;
    int disconnect_timeout;

    uint64_t bin_recv_count;
    uint64_t bin_send_count;

    uint64_t talk_start_time;


};

struct joyinside *_g_joyinside = NULL;

char *get_botid()
{
    return _g_joyinside?_g_joyinside->botid:NULL;
}

char *get_dev_token()
{
    return _g_joyinside?_g_joyinside->device_token:NULL;
}

static char *generate_cloud_uri()
{
    char access_sign[33] = {0x00};
    if (!_g_joyinside || 
        (strlen(_g_joyinside->accesskey_id) == 0) || 
        (strlen(_g_joyinside->accesskey_secert) == 0) || 
        (strlen(_g_joyinside->botid) == 0) 
    ) {
        joyinside_log_err("generate_cloud_uri params error.");
        return NULL;
    }
#define CLOUD_VERSION "V2"
    char *uri_params = ws_generate_auth_params(_g_joyinside->accesskey_id, 
            _g_joyinside->accesskey_secert, _g_joyinside->botid, CLOUD_VERSION, access_sign);
    if (!uri_params) {
        joyinside_log_err("ws_generate_auth_params error.\n");
        return NULL;
    }
#define JOYINSIDE_CLOUD_URI "wss://joyinside.jd.com/soulmate/voiceCall/v4\0"
    joyinside_log_debug("uri_params(%d): %s", strlen(uri_params), uri_params);
    int uri_len = strlen(uri_params) + strlen(JOYINSIDE_CLOUD_URI) + 1;
    joyinside_log_debug(">>>>uri len : %d", uri_len);
    char *uri = (char *)malloc(uri_len);
    if (!uri) {
        joyinside_log_err("OOM at alloc joyinside cloud uri params.");
        free(uri_params);
        return NULL;
    }
    memset(uri, 0x00, uri_len);
    snprintf(uri, uri_len, "%s%s", JOYINSIDE_CLOUD_URI, uri_params);
    free(uri_params);

    return uri;
}

static void set_status(int status)
{
    if (_g_joyinside->status_cb && _g_joyinside->status != status) {
        _g_joyinside->status_cb(status, _g_joyinside->user_ptr);
    }
    _g_joyinside->status = status;
}

#define AUDIO_DECODE_SIZE (1024*8)
static unsigned char *__tts_decode_buf = NULL;
static void audio_tts_process(cJSON *audio_obj)
{
    if (!audio_obj) {
        return;
    }

    cJSON *audioBase64 = cJSON_GetObjectItem(audio_obj, "audioBase64");
    if (!audioBase64 || !cJSON_IsString(audioBase64) || audioBase64->valuestring == NULL) {
        joyinside_log_debug("Not find audioBase64.");
        return;
    }
    if (__tts_decode_buf == NULL) {
        __tts_decode_buf = (unsigned char *)heap_caps_malloc(AUDIO_DECODE_SIZE, MALLOC_CAP_SPIRAM);
        if (!__tts_decode_buf) {
            joyinside_log_err("OOM at alloc decode buffer int PSRAM.");
            return;
        }
    }
    memset(__tts_decode_buf, 0x00, AUDIO_DECODE_SIZE);
    int slen = strlen(audioBase64->valuestring);
    size_t dlen = 0;
    //joyinside_log_debug(">>>Start decode src len = %d", slen);
    int ret = mbedtls_base64_decode(__tts_decode_buf, AUDIO_DECODE_SIZE, &dlen, 
            (const unsigned char *)audioBase64->valuestring, slen); 
    if(ret == 0) {
        //joyinside_player_play_opus(__tts_decode_buf, dlen);
        //opus_decodec_frame(__tts_decode_buf, dlen);
    }

    return;
}

static void tts_complete_event(cJSON *eventData_obj)
{
    joyinside_log_debug("tts_complete_event..");
    if (eventData_obj)
        printf("%s\n", cJSON_PrintUnformatted(eventData_obj));

    //joyinside_cloud_disconnect(0);
    
}

extern bool multi_dialogue_is_enable();
extern void joyinside_cloud_audio_send_stop();
extern bool app_audio_play_mp3(const char *uri);
extern bool app_audio_play_prompt_wav(const char *uri);
extern bool app_audio_asr_prompt();

static void asr_event(cJSON *content_obj)
{
    if (!content_obj) {
        return;
    }

    cJSON *textType_obj = cJSON_GetObjectItem(content_obj, "textType");
    if (!textType_obj && !cJSON_IsString(textType_obj) && !textType_obj->valuestring) {
        joyinside_log_warn("Not find the textType filed.");
        return;
    }
    
    cJSON *text_obj = cJSON_GetObjectItem(content_obj, "text");
    if (!text_obj || !cJSON_IsString(text_obj) || !text_obj->valuestring || (strlen(text_obj->valuestring) == 0)) {
        joyinside_log_debug("The ASR text empty.");
        return;
    }

    joyinside_log_debug("===ASR(%d): %s", strlen(text_obj->valuestring), text_obj->valuestring);

    if (strncmp(textType_obj->valuestring, "IS_FINAL", strlen(textType_obj->valuestring)) == 0) {
        joyinside_log_info("ASR IS_FINAL");
        joyinside_timer_reset(_g_joyinside->disconnect_timer, 
            _g_joyinside->disconnect_timeout);
            
        //app_audio_play_prompt_wav("file://v/d/s.wav");
        app_audio_asr_prompt();
        if (!multi_dialogue_is_enable()) {
            set_talk_status(0);
            //joyinside_cloud_audio_send_stop();
        }
    }
}

static void joyinside_event_process(cJSON *content_obj)
{
    cJSON *eventType_obj = cJSON_GetObjectItem(content_obj, "eventType");
    if (!eventType_obj || !cJSON_IsString(eventType_obj) || eventType_obj->valuestring == NULL) {
        joyinside_log_debug("Not find eventType.");
        return;
    }

    if ((strlen("TTS_COMPLETE") == strlen(eventType_obj->valuestring)) &&
        (strncmp( eventType_obj->valuestring, "TTS_COMPLETE", strlen(eventType_obj->valuestring)) == 0)) {
        //Do nothing.
        //printf("TTS_COMPLETE: %s\n", cJSON_PrintUnformatted(eventType_obj));
        tts_complete_event(NULL);
    } else if ( (strlen("CALL_AGENT_INTERRUPTED") == strlen(eventType_obj->valuestring)) && 
        (strncmp( eventType_obj->valuestring, "CALL_AGENT_INTERRUPTED", strlen(eventType_obj->valuestring)) == 0)) {
            //TODO, reset the opus and pcm buffer.
    } else if ((strlen("VOICE_CHAT_EXIT_EVENT") == strlen(eventType_obj->valuestring)) &&
        (strncmp( eventType_obj->valuestring, "VOICE_CHAT_EXIT_EVENT", strlen(eventType_obj->valuestring)) == 0)) {
            joyinside_log_debug("VOICE_CHAT_EXIT_EVENT. need close the ws connect. and exit this tolk");
            joyinside_cloud_disconnect(0, -1);
    } else if ((strlen("CALL_INTENT_END_EVENT") == strlen(eventType_obj->valuestring)) &&
        (strncmp( eventType_obj->valuestring, "CALL_INTENT_END_EVENT", strlen(eventType_obj->valuestring)) == 0)) {
            joyinside_log_debug("CALL_INTENT_END_EVENT. need close the ws connect. and exit this tolk");
            //joyinside_cloud_disconnect(0, -1);
    } else if((strlen("TTS_SENTENCE_START") == strlen(eventType_obj->valuestring)) &&
        (strncmp( eventType_obj->valuestring, "TTS_SENTENCE_START", strlen(eventType_obj->valuestring)) == 0)) {
        
        cJSON *data_obj = cJSON_GetObjectItem(content_obj, "eventData");
        if (!data_obj || !cJSON_IsObject(data_obj)) {
            joyinside_log_err("Not find the eventData object in TTS_SENTENCE_START.");
            return;
        }
        cJSON *text_obj = cJSON_GetObjectItem(data_obj, "text");
        if (!text_obj || !cJSON_IsString(text_obj) || text_obj->valuestring == NULL) {
            joyinside_log_err("The TTS_SENTENCE_START text is empty.");
            return;
        }
        joyinside_log_debug("The TTS_SENTENCE_START text is: %s\n", text_obj->valuestring);

        protocol_write_tts_sentence((uint8_t *)text_obj->valuestring, strlen(text_obj->valuestring), NULL);

    } else if((strlen("INTERRUPT") == strlen(eventType_obj->valuestring)) &&
        (strncmp( eventType_obj->valuestring, "INTERRUPT", strlen(eventType_obj->valuestring)) == 0)) {
            joyinside_log_debug(">>>>>INTERRUPT");
            joyinside_timer_reset(_g_joyinside->disconnect_timer, _g_joyinside->disconnect_timeout);
    } else if((strlen("CALL_AGENT_START_EVENT") == strlen(eventType_obj->valuestring)) &&
        (strncmp( eventType_obj->valuestring, "CALL_AGENT_START_EVENT", strlen(eventType_obj->valuestring)) == 0)) {
    } else {
        joyinside_log_debug(">>Not need process this event.");
        printf("this event: %s\n", cJSON_PrintUnformatted(content_obj));
    }

    return;
}

static void cloud_recv_process(cJSON *root)
{
    //printf("cloud recv process:\n%s\n", cJSON_PrintUnformatted(root));
    cJSON *code = cJSON_GetObjectItem(root, "code");
    if (!code || !cJSON_IsNumber(code)) {
        joyinside_log_debug("Not find code.");
        goto audio_process_end;
    }
    if (code->valueint != 200) {
        joyinside_log_debug("code is't 200, it's: %d", code->valueint);
        printf("recv: %s\n", cJSON_PrintUnformatted(root));
        goto audio_process_end;
    }
 
    cJSON *contentType = cJSON_GetObjectItem(root, "contentType");
    if (!contentType || !cJSON_IsString(contentType) || contentType->valuestring == NULL) {
        joyinside_log_debug("Not find contentType.");
        goto audio_process_end;
    }

    cJSON *content_obj = cJSON_GetObjectItem(root, "content");
    if (!content_obj || !cJSON_IsObject(content_obj)) {
        printf("event: %s\n", cJSON_Print(root));
        joyinside_log_debug("Not find content_obj.");
        goto audio_process_end;
    }

    if ((strlen("TTS") == strlen(contentType->valuestring)) &&
        (strncmp(contentType->valuestring, "TTS", strlen(contentType->valuestring)) == 0)) {
        audio_tts_process(content_obj);
        joyinside_timer_reset(_g_joyinside->disconnect_timer, 
                _g_joyinside->disconnect_timeout);
    } else if (strncmp(contentType->valuestring, "EVENT", strlen(contentType->valuestring)) == 0) {
        //printf("event [EVENT]: %s\n", cJSON_Print(root));
        joyinside_event_process(content_obj);
    } else if(strncmp(contentType->valuestring, "ASR", strlen(contentType->valuestring)) == 0) {
        printf("cloud recv process:\n%s\n", cJSON_PrintUnformatted(root));
        asr_event(content_obj); 
    } else {
        //printf("event: %s\n", cJSON_Print(root));
    }

audio_process_end:

    if (root) {
        cJSON_Delete(root);
    }
}

static void joyinside_ws_data_process(esp_websocket_event_data_t *data)
{
    switch(data->op_code) {
    case 0x00: //continue frame
        break;
    case WS_TRANSPORT_OPCODES_TEXT: //text frame, 0x01
        //WS_TRANSPORT_OPCODES_TEXT
        if (data->payload_len > WS_FRAME_MAX) {
            joyinside_log_warn("The ws binary frame too large(%d > %d), drop it.", data->payload_len, WS_FRAME_MAX);
            return;
        }
        if ((data->data_len + _g_joyinside->text_data_len) >= WS_FRAME_MAX) {
            joyinside_log_warn("The recv json to large, drop some data.");
            _g_joyinside->text_data_len = 0;
            return;
        }

        memcpy(_g_joyinside->text_data + _g_joyinside->text_data_len, data->data_ptr, data->data_len );
        _g_joyinside->text_data_len += data->data_len;
        _g_joyinside->text_data[_g_joyinside->text_data_len] = '\0';

        char *parse_ptr = NULL;
        while (1) {
            cJSON *root_obj = cJSON_ParseWithOpts((const char *)_g_joyinside->text_data, (const char **)&parse_ptr, 1);
            if (root_obj) {
                cloud_recv_process(root_obj);
                _g_joyinside->text_data_len -= (parse_ptr - _g_joyinside->text_data);
                //joyinside_log_debug("<<<<<<buf_ptr = %d\n", buf_ptr);
                if (_g_joyinside->text_data_len > 0) {
                    memmove(_g_joyinside->text_data, parse_ptr, _g_joyinside->text_data_len);
                } else {
                    //joyinside_log_debug(">>>>> data all process.");
                    break;
                }                    
            } else {
                if (_g_joyinside->text_data_len == WS_FRAME_MAX) {
                    _g_joyinside->text_data_len = 0;
                }
                joyinside_log_debug(">>>>> Parse json str is't json");
                break;
            }
        }
        break;
    case WS_TRANSPORT_OPCODES_BINARY: //0x02: //bin frame
        if (data->payload_len > WS_FRAME_MAX) {
            joyinside_log_err("The ws binary frame too large(%d > %d), drop it.", data->payload_len, WS_FRAME_MAX);
            return;
        }
        #if 0
        {
        
        static uint64_t _p_t = 0;
        uint64_t t = joyinside_get_timestamp_ms();
        if (t - _p_t > 60 ) {
            joyinside_log_debug(">>>>>>>>. audio recv limit: prev frame: %llu, curret frame: %llu, limit: %llu", 
            _p_t, t,  t - _p_t  );
        }
        _p_t = t;
        }
        #endif
#ifdef CONFIG_USE_US673_UART_CODEC
        {
        static uint32_t _bin_recv_count = 0;
        _bin_recv_count++;
        if (_bin_recv_count <= 3 || _bin_recv_count % 100 == 0) {
            joyinside_log_info("<WS> recv binary #%u, len=%d", _bin_recv_count, data->data_len);
        }
        }
        cias_send_play_data((const uint8_t *)data->data_ptr, data->data_len);
#else
        //joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_DEBUG, data->data_ptr, data->data_len);
        opus_decodec_frame(data->data_ptr, data->data_len);
#endif
        _g_joyinside->bin_recv_count += data->data_len;
        
        joyinside_timer_reset(_g_joyinside->disconnect_timer, 
            _g_joyinside->disconnect_timeout);
        break;        
    case WS_TRANSPORT_OPCODES_PING: //0x09: //ping
        joyinside_log_info("Recv the ping frame.");
        break;
    case WS_TRANSPORT_OPCODES_PONG: //0x0A: //pong
        joyinside_log_info("Recv the pong frame.");
        break;
    case 0x08://close
        #if 0
        _g_joyinside->is_connected = false;
        joyinside_cloud_audio_send_stop();
        //esp_event_post(APP_JOYISNIDE_EVENTS, APP_EVENT_WS_DISCONNECTED, NULL, 0, portMAX_DELAY);
        set_status(JOYINSIDE_AI_CLOUD_STATE_DISCONNECT);
        #endif
        joyinside_log_info("Recv the joyinside close frame.");
        break;
    default:

        break;
    }
}

extern void joyinside_cloud_audio_send_start();
extern void joyinside_cloud_audio_send_stop();

static void joyinside_event_handler(void *handler_args, esp_event_base_t event_base,
                                  int32_t event_id, void *event_data)
{
    esp_websocket_event_data_t *data = (esp_websocket_event_data_t *)event_data;
    
    switch (event_id) {
        case WEBSOCKET_EVENT_CONNECTED:
            joyinside_log_info("WebSocket已连接");
            _g_joyinside->bin_recv_count = _g_joyinside->bin_send_count = 0;
            _g_joyinside->talk_start_time = joyinside_get_timestamp_ms();
            _g_joyinside->is_connected = true;
            //esp_event_post(APP_JOYISNIDE_EVENTS, APP_EVENT_JOYINSIDE_CONNECTED, NULL, 0, portMAX_DELAY);
            joyinside_timer_reset(_g_joyinside->disconnect_timer, _g_joyinside->disconnect_timeout);
            //send first update
            audio_message_reset(_g_joyinside->msg);
   
            if (audio_init_event_send(NULL, _g_joyinside->msg) < 0 ) {
                joyinside_log_err("audio init send error.");
                joyinside_cloud_disconnect(0, -1);
            }

            joyinside_cloud_audio_send_start();
            set_status(JOYINSIDE_AI_CLOUD_STATE_CONNECT_SUCCESS);
            break;
         case WEBSOCKET_EVENT_DATA:
            joyinside_ws_data_process(data);
            break;

            
        case WEBSOCKET_EVENT_ERROR:
            joyinside_log_err("WebSocket erroe event");
            joyinside_log_err("SSL err: %d", data->error_handle.esp_tls_last_esp_err);
            joyinside_log_err("SSL mbedtls err: %d", data->error_handle.esp_tls_stack_err);
            joyinside_log_err("SSL mbedtls flags: 0x%x", data->error_handle.esp_tls_cert_verify_flags);

        case WEBSOCKET_EVENT_DISCONNECTED:
            joyinside_log_info("WebSocket disconnect");
         case WEBSOCKET_EVENT_CLOSED:
            joyinside_log_info("WebSocket cloesed.");
            joyinside_timer_stop(_g_joyinside->disconnect_timer);
            joyinside_cloud_audio_send_stop();
            _g_joyinside->is_connected = false;

            joyinside_log_info("This talk recv bin %llu Bytes, send bin %llu Bytes, time %llums", 
                    _g_joyinside->bin_recv_count, _g_joyinside->bin_send_count, joyinside_get_timestamp_ms() - _g_joyinside->talk_start_time);
            
            //joyinside_log_debug(">>>>>> _g_joyinside->disconnect_notify: %d", _g_joyinside->disconnect_notify);
            #ifndef CONFIG_VENDOR_MEILING
            _g_joyinside->disconnect_notify = -1;
            #endif
            if (_g_joyinside->disconnect_notify >= 0) {
                set_status(JOYINSIDE_AI_CLOUD_STATE_DISCONNECT_NOTICY_0);
            } else {
                set_status(JOYINSIDE_AI_CLOUD_STATE_DISCONNECT);
            }
            _g_joyinside->disconnect_notify = -1;
            break;
        default:
            break;
    }
}

int joyinside_cloud_connect()
{
    if (!_g_joyinside || !_g_joyinside->client) {
        return JOYINSIDE_ERR_NOT_INIT;
    }

    if ( _g_joyinside->is_connected ) {
        return JOYINSIDE_ERR_BUSY;
    }

    if (strlen(_g_joyinside->accesskey_id) == 0) {
        if ((get_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_ID, 
            _g_joyinside->accesskey_id, sizeof(_g_joyinside->accesskey_id)) != JOYINSIDE_OK) &&
            (strlen(_g_joyinside->accesskey_id) == 0)) {
            joyinside_log_err("Get acceskey_id failed.");
            return JOYINSIDE_ERR_FAIL;
        }
    }

    if (strlen(_g_joyinside->accesskey_secert) == 0) {
        if ((get_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_SECERT, 
                _g_joyinside->accesskey_secert, sizeof(_g_joyinside->accesskey_secert)) != JOYINSIDE_OK) &&
            (strlen(_g_joyinside->accesskey_secert) == 0)) {
            joyinside_log_err("Get accesskey_secert failed.");
            return JOYINSIDE_ERR_FAIL;
        }
    }

    if (strlen(_g_joyinside->botid) == 0) {
        if ((get_info_by_key(JOYINSIDE_KV_JOYINSIDE_BOTID, 
                _g_joyinside->botid, sizeof(_g_joyinside->botid)) != JOYINSIDE_OK) &&
            (strlen(_g_joyinside->botid) == 0)){
            joyinside_log_err("Get botid failed.");
            return JOYINSIDE_ERR_FAIL;
        }
    }

    if (strlen(_g_joyinside->device_token) == 0) {
        if ((get_info_by_key(JOYINSIDE_KV_DEVICETOKEN, 
                _g_joyinside->device_token, sizeof(_g_joyinside->device_token)) != JOYINSIDE_OK) &&
            (strlen(_g_joyinside->device_token) == 0)){
            joyinside_log_err("Get device_token failed.");
            return JOYINSIDE_ERR_FAIL;
        }
    }

    char *uri = generate_cloud_uri();
    if (!uri) {
        set_status(JOYINSIDE_AI_CLOUD_STATUS_INFO_CHECK);
        return JOYINSIDE_ERR_FAIL;
    }
    
    if (esp_websocket_client_set_uri(_g_joyinside->client, uri ) != ESP_OK) {
        free(uri);
        return JOYINSIDE_ERR_INVALID_ARG;
    }

    // 启动WebSocket客户端
    if (esp_websocket_client_start(_g_joyinside->client) != ESP_OK) {
        free(uri);
        return JOYINSIDE_ERR_FAIL;
    }
    
    joyinside_log_info("WebSocket客户端初始化成功");
    free(uri);
    set_status(JOYINSIDE_AI_CLOUD_STATE_START_CONNECT);
    return JOYINSIDE_ERR_OK;
}

int joyinside_cloud_disconnect(int wait, int notify)
{   
    if ( !_g_joyinside || !_g_joyinside->client ) {
        return JOYINSIDE_ERR_FAIL;
    }
    joyinside_cloud_audio_send_stop();
#ifdef CONFIG_USE_US673_UART_CODEC
    cias_send_play_data_end();
#else
    opus_encodec_queue_reset();
#endif
    _g_joyinside->disconnect_notify = notify;    
    set_status(JOYINSIDE_AI_CLOUD_STATE_WANT_CLOSE);
    
    while (wait && joyinside_cloud_is_conneced()) {
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    return JOYINSIDE_ERR_OK;
}

void joyinside_cloud_want_disconect()
{
    if (_g_joyinside && _g_joyinside->client && esp_websocket_client_is_connected(_g_joyinside->client)) {
        joyinside_log_info("ws client close.");
        //esp_websocket_client_stop(_g_joyinside->client);
        esp_websocket_client_close(_g_joyinside->client, pdMS_TO_TICKS(600));
        joyinside_log_info("ws client close end.");
    }
    int c = 0;
    while (_g_joyinside && _g_joyinside->is_connected) {
        if (c++ < 60) {
            vTaskDelay(pdMS_TO_TICKS(100)); //6000 ms has connected, force to stop
        } else {
            if (esp_websocket_client_stop(_g_joyinside->client) != ESP_OK) {
                joyinside_log_err("Client stop error.");
                break;
            }
        }
        
    }
    return;
}

int joyinside_cloud_is_conneced()
{
    if (_g_joyinside && _g_joyinside->client && _g_joyinside->is_connected && esp_websocket_client_is_connected(_g_joyinside->client)) {
        return 1;
    }
    return 0;
}

void joyinside_cloud_deinit()
{
    if (!_g_joyinside) {
        return;
    }
    joyinside_cloud_disconnect(1, -1);

    if (_g_joyinside->text_data) {
        free(_g_joyinside->text_data);
    }

    if (_g_joyinside->client) {
        esp_websocket_client_destroy(_g_joyinside->client);
        free(_g_joyinside->client);
        _g_joyinside->client = NULL;
    }

    free(_g_joyinside);
    _g_joyinside = NULL;

}

int joyinside_ws_write_text(unsigned char *text, int len)
{
    int r = 0, s = 0;
    while (s < len) {
        r = esp_websocket_client_send_text(_g_joyinside->client, (const char *)text+s, len-s, pdMS_TO_TICKS(6000));
        if (r <= 0) {
            break;
        }
        s += r;
    }
    if ( s == len ) {
        return JOYINSIDE_OK;
    }
    return JOYINSIDE_ERR_FAIL;
}

int joyinside_ws_write_bin(unsigned char *bin, int len)
{
    int r = 0, s = 0;
    while (s < len) {
        r = esp_websocket_client_send_bin(_g_joyinside->client, (const char *)bin+s, len-s, pdMS_TO_TICKS(6000));
        if (r <= 0) {
            break;
        }
        s += r;
    }
    if ( s == len ) {
        return JOYINSIDE_OK;
    }
    return JOYINSIDE_ERR_FAIL;
}

#define OPUS_FRAME_MS 60
#define AUDIO_S_RATE 16000
#define AUDIO_S_CHANNEL 1
#define AUDIO_S_BIT 16
#define AUDIO_S_FRAME_SIZE (AUDIO_S_RATE * OPUS_FRAME_MS / 1000 * 2)

#define OPUS_BUFF_SIZE (512)

void joyinside_cloud_audio_send_start()
{
    if(_g_joyinside && _g_joyinside->event) {
        xEventGroupSetBits(_g_joyinside->event, AUDIO_SEND_EVENT_ID);
    }
}

void joyinside_cloud_audio_send_stop()
{
    if (_g_joyinside && _g_joyinside->event) {
        joyinside_log_debug(">>>>>>audio stop send.");
        xEventGroupClearBits(_g_joyinside->event, AUDIO_SEND_EVENT_ID);
    }
}

#define OPUS_FRAM_MAX (512)
extern QueueHandle_t opus_get_encodec_queue();

static void joyinside_cloud_send_task(void *arg)
{
    unsigned char* opus = (unsigned char *)heap_caps_malloc(OPUS_FRAM_MAX, MALLOC_CAP_SPIRAM);
    if (!opus) {
        joyinside_log_err("OOM at alloc opus buff.");
        goto joyinside_cloud_send_task_end;
    }

    int err = 0;
    uint64_t send = 0;
    QueueHandle_t send_queue = NULL;
#ifndef CONFIG_USE_US673_UART_CODEC
    while ( _g_joyinside->running ) {
        send_queue = opus_get_encodec_queue();
        if (!send_queue) {
            vTaskDelay(pdMS_TO_TICKS(1000*10));
            continue;
        }  else {
            break;
        }
    }
#endif
    int olen = 0;
    while (_g_joyinside->running ) {

        xEventGroupWaitBits(_g_joyinside->event, 
                AUDIO_SEND_EVENT_ID, pdFALSE, pdFALSE, portMAX_DELAY);

        if (!_g_joyinside->running) {
            break;
        }
        if (!joyinside_cloud_is_conneced()) {
            xEventGroupClearBits(_g_joyinside->event, AUDIO_SEND_EVENT_ID);
            continue;
        }

#ifdef CONFIG_USE_US673_UART_CODEC
        olen = cias_recv_encode_data(opus, OPUS_FRAM_MAX, 100);
        if (olen > 0) {
            if (joyinside_ws_write_bin(opus, olen) == JOYINSIDE_OK) {
                _g_joyinside->bin_send_count += olen;
                if (send++ % 100 == 0) {
                    joyinside_log_debug("Ws send audio bin frame: %llu", send);
                }
            } else {
                if ( !joyinside_cloud_is_conneced() ) {
                    xEventGroupClearBits(_g_joyinside->event, AUDIO_SEND_EVENT_ID);
                }
                joyinside_log_warn("ws bin send failed. drop the opus data.");
            }
        }
#else
        if ( xQueueReceive(send_queue, opus, portMAX_DELAY) == pdPASS) {
            olen = *(int*)opus;
#if 1
            if (joyinside_ws_write_bin(opus+sizeof(int), olen) == JOYINSIDE_OK) {
                 _g_joyinside->bin_send_count += olen;
                if (send++ % 100 == 0) {
                    joyinside_log_debug("Ws send audio bin frame: %llu", send);
                }
            } else {
                if ( !joyinside_cloud_is_conneced() ) {
                    xEventGroupClearBits(_g_joyinside->event, AUDIO_SEND_EVENT_ID);
                    //esp_websocket_client_stop();
                }
                joyinside_log_warn("ws bin send failed. drop the opus data.");
            } 
#else
        if (audio_message_send(NULL, _g_joyinside->msg, opus+sizeof(int), (size_t)*(int*)opus) < 0) {
            joyinside_log_warn("audio_message_send failed, drop the opus data.");
            continue;
        } 
#endif
           
        } else {
            xEventGroupClearBits(_g_joyinside->event, AUDIO_SEND_EVENT_ID);
        }
#endif
    }

joyinside_cloud_send_task_end:
    if (opus) {
        heap_caps_free(opus);
        opus = NULL;
    }

    joyinside_log_info("ws audio send task stop.");
    vTaskDelete(NULL);
}


void joyinside_interrupt_talk()
{
    if (_g_joyinside && _g_joyinside->msg && _g_joyinside->is_connected == true) {
        audio_interrupt_send(NULL, _g_joyinside->msg);
    }
}

static void joyinside_cloud_timeout(joyinside_timer_t *t, void *p)
{
    _g_joyinside->is_connected = false;
    joyinside_log_info("Time out to close the ws connect.");
    joyinside_cloud_disconnect(0, -1);
}

int joyinside_cloud_init(joyinside_cloud_status_cb statuscb, void *user_ptr)
{   
    if (_g_joyinside) {
        return JOYINSIDE_ERR_FAIL;
    }
    _g_joyinside = (struct joyinside *)malloc(sizeof(struct joyinside));
    if (!_g_joyinside) {
        joyinside_log_err("OOM at alloc joyinside handler.");
        return JOYINSIDE_ERR_NO_MEM;
    }
    memset(_g_joyinside, 0x00, sizeof(struct joyinside));

    _g_joyinside->status_cb = statuscb;
    _g_joyinside->user_ptr = user_ptr;
    _g_joyinside->disconnect_notify = -1;

    esp_websocket_client_config_t ws_cfg = {
        .task_prio = 5,
        .task_stack = 10*1024,
        .buffer_size = 16384,
        .ping_interval_sec = 10,
        .pingpong_timeout_sec = 30,
        .disable_auto_reconnect = true,
        .network_timeout_ms = JOYINSDIE_CONNECT_TIMEOUT_MS,
        .crt_bundle_attach = esp_crt_bundle_attach,
        //.transport = WEBSOCKET_TRANSPORT_OVER_SSL,
    };

    _g_joyinside->client = esp_websocket_client_init(&ws_cfg);
    if (!_g_joyinside->client) {
        joyinside_log_err("Create joyinside websocket error.");
        joyinside_cloud_deinit();
        return JOYINSIDE_ERR_FAIL;
    }

    _g_joyinside->text_data = heap_caps_malloc(WS_FRAME_MAX, MALLOC_CAP_SPIRAM);
    if (!_g_joyinside->text_data) {
        joyinside_cloud_deinit();
        joyinside_log_err("OOM at alloc text buffer");
        joyinside_cloud_deinit();
        return JOYINSIDE_ERR_FAIL;

    }

    if (!_g_joyinside->msg) {
        _g_joyinside->msg = audio_message_create(global_get_did());
        if (!_g_joyinside->msg) {
            joyinside_log_err("audio_message_create failed.\n");
            joyinside_cloud_deinit();
            return JOYINSIDE_ERR_FAIL;
        }
    }
    
    // 注册事件处理函数
    if (esp_websocket_register_events(_g_joyinside->client, WEBSOCKET_EVENT_ANY, joyinside_event_handler, NULL) != ESP_OK) {
        joyinside_cloud_deinit();
        return JOYINSIDE_ERR_FAIL;
    }

    _g_joyinside->event = xEventGroupCreate();
    if (!_g_joyinside->event) {
        joyinside_log_err("xEventGroupCreate player event failed.");
        joyinside_cloud_deinit();
        return JOYINSIDE_ERR_FAIL;
    }
    //xEventGroupSetBits(_g_joyinside->event, AUDIO_SEND_EVENT_ID);

#define AI_SEND_TASK_STACK (64*1024)
#if 0
    if (!_g_joyinside->send_stack) {
        _g_joyinside->send_stack = (StackType_t *)heap_caps_malloc(
                                    AI_SEND_TASK_STACK * sizeof(StackType_t),
                                    MALLOC_CAP_SPIRAM);
        if (!_g_joyinside->send_stack) {
            joyinside_log_err("OOM at alloc joyinside send stack.");
            joyinside_cloud_deinit();
            return JOYINSIDE_ERR_FAIL;
        }
    }
    if (!_g_joyinside->send_tcb) {
        _g_joyinside->send_tcb = (StaticTask_t *)malloc(sizeof(StaticTask_t));
        if (!_g_joyinside->send_tcb) {
            joyinside_log_err("OOM at alloc joyinside send tcp.");
            joyinside_cloud_deinit();
            return JOYINSIDE_ERR_FAIL;
        }
    }
    
    
    _g_joyinside->send_task_hander = 
        xTaskCreateStaticPinnedToCore(joyinside_cloud_send_task, "audio_s", 
            AI_SEND_TASK_STACK, NULL, 5, _g_joyinside->send_stack, _g_joyinside->send_tcb, 1);
    
    #endif
    _g_joyinside->running = 1;
    int ret = xTaskCreatePinnedToCoreWithCaps(joyinside_cloud_send_task, "audio_s", 
            AI_SEND_TASK_STACK, NULL, 9, &_g_joyinside->send_task_hander, tskNO_AFFINITY, MALLOC_CAP_SPIRAM);
    if ( ret != pdPASS || !_g_joyinside->send_task_hander ) {
        joyinside_log_err("xTaskCreateStaticPinnedToCore send stask error.");
        joyinside_cloud_deinit();
        return JOYINSIDE_ERR_FAIL;
    }

    _g_joyinside->disconnect_timer = joyinside_timer_create("ws_disc", 0, joyinside_cloud_timeout, NULL);
    if (!_g_joyinside->disconnect_timer) {
        joyinside_log_err("joyinside_timer_create disconnect timer failed.");
        joyinside_cloud_deinit();
        return JOYINSIDE_ERR_FAIL;
    }
    _g_joyinside->disconnect_timeout = AUDIO_NOT_TALK_DEFAULT_TIMEOUT;
    get_info_by_key(JOYINSIDE_KV_JOYINSIDE_TALK_TIMEOUT, 
            (char *)&_g_joyinside->disconnect_timeout, 
            sizeof(_g_joyinside->disconnect_timeout));

    set_status(JOYINSIDE_AI_CLOUD_STATUS_INIT);
    return JOYINSIDE_ERR_OK;
}