

#include <stdio.h>
#include <stdlib.h>
#include <string.h>


#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

#include "esp_heap_caps.h"
#include "base64.h"

#include <errno.h>

/* lwIP头文件 */
#include "lwip/sockets.h"
#include "lwip/netdb.h"
#include "lwip/err.h"
#include "lwip/sys.h"
#include "lwip/inet.h"

#include "mbedtls/base64.h"

#include "ws_params.h"
#include "audio_message.h"
#include "joyinside_websocket.h"
#include "joyinside_log.h"
#include "joyinside_err.h"
#include "joyinside_timer.h"
#include "joyinside_player.h"
#include "joyinside_kv.h"
#include "joyinside_http.h"
#include "hmac_signature.h"
#include "joyinside_time.h"
#include "params.h"
#include "joyinside_log.h"
#include "dev_info.h"
//#include "dev_info.h"
#include "ws_connect.h"

#include "version.h"

#include "state.h"
#include "joyinside_event.h"

#include "joyinside_mutex.h"

#include "protocol.h"

#ifdef USE_OPUS_ENCODE
#include "opus.h"
#endif

#include "afe.h"
#include "cJSON.h"

#ifdef CONFIG_USE_US673_UART_CODEC
#include "cias_uart_codec.h"
#endif

#define DEFAULT_UID "jdIoT\0"

#ifndef TEST_JOYINSIDE_CLOUD
#define JOYINSIDE_CLOUD_URI "wss://joyinside.jd.com/soulmate/voiceCall/v4\0"
#else
#define JOYINSIDE_CLOUD_URI "wss://pre-joyinside-out.3.cn/soulmate/voiceCall/v4"
#endif

#define AI_SEND_TASK_STACK (32*1024)
#define AI_PROCESS_TASK_STACK (32*1024)

extern int get_info_by_key(char *key, char *buf, int len);
extern char *global_get_did();

struct joyinside_cloud {
    int status;
    int running;
    void *ws_handler;
    joyinside_mutex_t *mutex;
    joyinside_timer_t *timer;
    TaskHandle_t process_task_hander;
    TaskHandle_t send_task_hander;
    audio_message_t *msg;

    uint8_t *recv_audio_data;
    int recv_audio_data_len;

    joyinside_cloud_status_cb status_cb;
    void *user_ptr;

    char botid[64];
    char accesskey_id[64];
    char accesskey_secert[64];
    char device_token[64];

    StaticTask_t *process_tcb;
    StackType_t *process_stack;

    StaticTask_t *send_tcb;
    StackType_t *send_stack;
};

#define AUDIO_CACHE_SIZE (16*1024*5) //5s * 16K

typedef struct joyinside_cloud joyinside_cloud_t;

joyinside_cloud_t *__global_cloud = NULL;

char *get_botid()
{
    return __global_cloud?__global_cloud->botid:NULL;
}

char *get_dev_token()
{
    return __global_cloud?__global_cloud->device_token:NULL;
}

char *get_uid()
{
    return DEFAULT_UID;
}

int joyinside_cloud_disconnect(int wait)
{
    if (__global_cloud) {
        __global_cloud->running = 0;
        if (wait) {
            joyinside_log_debug(">>>>>>>>>>> stop disconnct ");
            while (__global_cloud->process_task_hander && eTaskGetState(__global_cloud->process_task_hander) != eDeleted) {
                vTaskDelay(pdMS_TO_TICKS(100)); // 延迟一段时间，避免频繁查询
                __global_cloud->running = 0;
            }
        }
    }
    return 0;
}

static void joyinside_ai_cloud_set_status(int status)
{
    
    if (__global_cloud->status_cb && __global_cloud->status != status) {
        __global_cloud->status_cb(status, __global_cloud->user_ptr);
    }
    __global_cloud->status = status;
}

void joyinside_cloud_deinit()
{
    joyinside_log_info("Joyinisde cloud deinit.");
    joyinside_cloud_disconnect(1);
    audio_message_free(__global_cloud->msg);
    if (__global_cloud->recv_audio_data) {
        heap_caps_free(__global_cloud->recv_audio_data);
        __global_cloud->recv_audio_data = NULL;
    }
    if (__global_cloud->mutex) {
        joyinside_mutex_destory(__global_cloud->mutex);
        __global_cloud->mutex = NULL;
    }

    if (__global_cloud->process_tcb) {
        free(__global_cloud->process_tcb);
        __global_cloud->process_tcb = NULL;
    }
    if (__global_cloud->process_stack) {
        heap_caps_free(__global_cloud->process_stack);
        __global_cloud->process_stack = NULL;
    }

    if (__global_cloud->send_tcb) {
        free(__global_cloud->send_tcb);
        __global_cloud->send_tcb = NULL;
    }
    if (__global_cloud->send_stack) {
        heap_caps_free(__global_cloud->send_stack);
        __global_cloud->send_stack = NULL;
    }

    free(__global_cloud);
    __global_cloud = NULL;
}

int joyinside_cloud_init(joyinside_cloud_status_cb status_cb, void *user_ptr)
{
    if (__global_cloud) {
        return JOYINSIDE_ERR_BUSY;
    }
    joyinside_log_info("joyinsid cloud init.");
    if ( !__global_cloud) {
        __global_cloud = (joyinside_cloud_t *)malloc(sizeof(joyinside_cloud_t));
        if (!__global_cloud) {
            joyinside_log_err("OOM at alloc joyinside cloud handler");
            return JOYINSIDE_ERR_NO_MEM;
        }
        memset(__global_cloud, 0x00, sizeof(joyinside_cloud_t));
    }

    if (!__global_cloud->msg) {
        __global_cloud->msg = audio_message_create(global_get_did());
        if (!__global_cloud->msg) {
            joyinside_log_err("audio_message_create failed.\n");
            joyinside_cloud_deinit();
            return JOYINSIDE_ERR_FAIL;
        }
    }

    if (!__global_cloud->recv_audio_data) {
        __global_cloud->recv_audio_data = (uint8_t *)heap_caps_malloc(AUDIO_CACHE_SIZE, MALLOC_CAP_SPIRAM);
        if (!__global_cloud->recv_audio_data) {
            joyinside_log_err("OOM at alloc recv in PSRAM.");
            joyinside_cloud_deinit();
            return JOYINSIDE_ERR_FAIL;
        }
        memset(__global_cloud->recv_audio_data, 0x00, AUDIO_CACHE_SIZE);
    }
    __global_cloud->recv_audio_data_len = 0;

    if (!__global_cloud->mutex ) {
        __global_cloud->mutex = joyinside_mutex_create();
        if (!__global_cloud->mutex) {
            joyinside_log_err("OOM at create mutex in joyinside cloud init.");
            joyinside_cloud_deinit();
            return JOYINSIDE_ERR_FAIL;
        }
    } 
    __global_cloud->status_cb = status_cb;

    if (!__global_cloud->send_stack) {
        __global_cloud->send_stack = (StackType_t *)heap_caps_malloc(
                                    AI_SEND_TASK_STACK * sizeof(StackType_t),
                                    MALLOC_CAP_SPIRAM);
        if (!__global_cloud->send_stack) {
            joyinside_log_err("OOM at alloc joyinside send stack.");
            joyinside_cloud_deinit();
            return JOYINSIDE_ERR_FAIL;
        }
    }
    
    if (!__global_cloud->send_tcb) {
        __global_cloud->send_tcb = (StaticTask_t *)malloc(sizeof(StaticTask_t));
        if (!__global_cloud->send_tcb) {
            joyinside_log_err("OOM at alloc joyinside send tcp.");
            joyinside_cloud_deinit();
            return JOYINSIDE_ERR_FAIL;
        }
    }

    if (!__global_cloud->process_stack) {
        __global_cloud->process_stack = (StackType_t *)heap_caps_malloc(
                                    AI_SEND_TASK_STACK * sizeof(StackType_t),
                                    MALLOC_CAP_SPIRAM);
        if (!__global_cloud->process_stack) {
            joyinside_log_err("OOM at alloc joyinside send stack.");
            joyinside_cloud_deinit();
            return JOYINSIDE_ERR_FAIL;
        }
    }
    
    if (!__global_cloud->process_tcb) {
        __global_cloud->process_tcb = (StaticTask_t *)malloc(sizeof(StaticTask_t));
        if (!__global_cloud->process_tcb) {
            joyinside_log_err("OOM at alloc joyinside send tcp.");
            joyinside_cloud_deinit();
            return JOYINSIDE_ERR_FAIL;
        }
    }

    joyinside_ai_cloud_set_status(JOYINSIDE_AI_CLOUD_STATUS_INIT);
    return 0;    
}

static char *generate_cloud_uri()
{
    char access_sign[33] = {0x00};
    if (!__global_cloud || 
        (strlen(__global_cloud->accesskey_id) == 0) || 
        (strlen(__global_cloud->accesskey_secert) == 0) || 
        (strlen(__global_cloud->botid) == 0) 
    ) {
        joyinside_log_err("generate_cloud_uri params error.");
        return NULL;
    }

    char *uri_params = ws_generate_auth_params(__global_cloud->accesskey_id, 
            __global_cloud->accesskey_secert, __global_cloud->botid, CLOUD_VERSION, access_sign);
    if (!uri_params) {
        joyinside_log_err("ws_generate_auth_params error.\n");
        return NULL;
    }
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
#define AUDIO_DECODE_SIZE (1024*8)
static unsigned char *__tts_decode_buf = NULL;
static void audio_tts_process(cJSON *audio_obj)
{
    if (!audio_obj) {
        return;
    }
    //printf("audio: %s\n", cJSON_PrintUnformatted(audio_obj));
  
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
#ifdef CONFIG_USE_US673_UART_CODEC
        cias_send_play_data(__tts_decode_buf, dlen);
#endif
        //joyinside_player_play_opus(__tts_decode_buf, dlen);
        //app_audio_play_opus(__tts_decode_buf, dlen);
    }

    #if 0
    //joyinside_log_debug(">>>end decode dst len: %d", dlen);
    //joyinside_player_play_opus(buff, dlen);
    //Save the audio in mem
    //if (ret == 0) {
        //joyinside_log_debug(">>>>> decode result: %d, audio len: %d", ret, dlen);
    static uint16_t _o_index = 0;
    if ((dlen + __global_cloud->recv_audio_data_len) < AUDIO_CACHE_SIZE) {
            struct opus_header header = {
            .name = OPUS_NAME,
            .len = dlen,
            .index = ++_o_index
        };

        memcpy(__global_cloud->recv_audio_data + __global_cloud->recv_audio_data_len, &header, sizeof(header));
        __global_cloud->recv_audio_data_len += sizeof(header);
        memcpy(__global_cloud->recv_audio_data + __global_cloud->recv_audio_data_len, buff, dlen);
        __global_cloud->recv_audio_data_len += dlen;

        joyinside_player_play_opus(__global_cloud->recv_audio_data, __global_cloud->recv_audio_data_len);
        __global_cloud->recv_audio_data_len = 0;
    }
    #endif
    //}
    #if 0

    //if (__global_cloud->recv_audio_data_len % 1000 == 0) {
    //joyinside_log_debug(">>>__global_cloud->recv_audio_data_len = %d", __global_cloud->recv_audio_data_len);
    //}

    cJSON *finish_obj = cJSON_GetObjectItem(audio_obj, "finish");
    if (finish_obj && cJSON_IsBool(finish_obj) && cJSON_IsTrue(finish_obj)) {
        joyinside_log_debug(">>>>play the recv audio %d.", __global_cloud->recv_audio_data_len);
        joyinside_player_play_opus(__global_cloud->recv_audio_data, __global_cloud->recv_audio_data_len);
        __global_cloud->recv_audio_data_len = 0;
    }
    #endif

    //heap_caps_free(buff);
    return;
    //AUDIO_CODEC_OPUS
}

static void tts_complete_event(cJSON *eventData_obj)
{
#if 0
    event: {
        "code": 200,
        "msg":  "Event success",
        "requestId":    "1ff9f08f-019b-460a-aaee-7e9734a3f109",
        "mid":  "1ff9f08f-019b-460a-aaee-7e9734a3f109_110714_4",
        "contentType":  "EVENT",
        "content":      {
                "roundId":      "1ff9f08f-019b-460a-aaee-7e9734a3f109_110714_4",
                "eventType":    "TTS_COMPLETE",
                "eventData":    {
                        "time": 1765768085933
                }
        },
        "t":    1765768085933
#endif
    //joyinside_log_debug(">>>>play the recv audio %d.", __global_cloud->recv_audio_data_len);
    //joyinside_player_play_pcm(__global_cloud->recv_audio_data, __global_cloud->recv_audio_data_len);
    //__global_cloud->recv_audio_data_len = 0;
    //if (get_talk_status())
    //set_talk_status(0);
}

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
        joyinside_player_play_wav_file("file://v/d/s.wav");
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
        tts_complete_event(NULL);
    } else if ( (strlen("CALL_AGENT_INTERRUPTED") == strlen(eventType_obj->valuestring)) && 
        (strncmp( eventType_obj->valuestring, "CALL_AGENT_INTERRUPTED", strlen(eventType_obj->valuestring)) == 0)) {
            __global_cloud->recv_audio_data_len = 0;
    } else if ((strlen("VOICE_CHAT_EXIT_EVENT") == strlen(eventType_obj->valuestring)) &&
        (strncmp( eventType_obj->valuestring, "VOICE_CHAT_EXIT_EVENT", strlen(eventType_obj->valuestring)) == 0)) {
            joyinside_log_debug("VOICE_CHAT_EXIT_EVENT. need close the ws connect. and exit this tolk");
            joyinside_cloud_disconnect(0);
            //joyinside_player_play_wav_file("file://v/d/bye.wav");
#if 0
        event: {
                "code": 200,
                "msg":  "Event success",
                "requestId":    "de6d4696-019b-4ea8-8d51-47cc43960a03",
                "mid":  "de6d4696-019b-4ea8-8d51-47cc43960a03_104103_21",
                "contentType":  "EVENT",
                "content":      {
                        "roundId":      "de6d4696-019b-4ea8-8d51-47cc43960a03_104103_21",
                        "eventType":    "VOICE_CHAT_EXIT_EVENT",
                        "eventData":    {
                                "msg":  "重要事件测试消息",
                                "data": {
                                        "testDefault":  "testDefault"
                                },
                                "type": "VOICE_CHAT_EXIT_EVENT"
                        }
                },
                "t":    1768963645467
        }
#endif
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

#if 0
    event: {
        "code": 200,
        "msg":  "Event success",
        "requestId":    "1dcca85c-019c-4989-ac70-cc8c226ad454",
        "mid":  "1dcca85c-019c-4989-ac70-cc8c226ad454_180119_28",
        "contentType":  "EVENT",
        "content":      {
                "roundId":      "1dcca85c-019c-4989-ac70-cc8c226ad454_180119_28",
                "eventType":    "TTS_SENTENCE_START",
                "eventData":    {
                        "time": 1770026673081,
                        "text": "..东东还在进化中，"
                }
        },
        "t":    1770026673081
    }
#endif
     } else if((strlen("CALL_AGENT_START_EVENT") == strlen(eventType_obj->valuestring)) &&
        (strncmp( eventType_obj->valuestring, "CALL_AGENT_START_EVENT", strlen(eventType_obj->valuestring)) == 0)) {
            //CALL_AGENT_START_EVENT
            //joyinside_player_play_wav_file("file://v/d/s.wav");

    } else {

    }

    return;
}

static void cloud_recv_process(cJSON *root)
{
    //printf("cloud recv process:\n%s\n", cJSON_Print(root));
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
    #if 0
    cJSON *mid_obj = cJSON_GetObjectItem(root, "mid");
    if (!mid_obj || !cJSON_IsString(mid_obj) || mid->valuestring == NULL) {
        joyinside_log_debug("Not find mid.");
        goto audio_process_end;
    }
    
    if (!__global_cloud ||
        !__global_cloud->msg ||
        (strlen(__global_cloud->msg->mid) != strlen(mid_obj->valuestring)) ||
        (strncmp(__global_cloud->msg->mid, mid_obj->valuestring, strlen(mid_obj->valuestring) != 0))) {
            
            joyinside_log_debug("The message mid ins't match, drop it. curr(%s), recv(%d)",
                     __global_cloud->msg->mid, mid_obj->valuestring);
            printf("%s\n", cJSON_Print(root));
            goto audio_process_end;
    }
    #endif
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
    } else if (strncmp(contentType->valuestring, "EVENT", strlen(contentType->valuestring)) == 0) {
        //printf("event: %s\n", cJSON_Print(root));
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

#define WS_READ_BUF_LEN (1024*9)
#define WS_WRITE_BUF_LEN (1024*2)

//#define OPUS_FRAME_MS 40
#define OPUS_FRAME_MS 60
#define AUDIO_S_RATE 16000
#define AUDIO_S_CHANNEL 1
#define AUDIO_S_BIT 16
#define AUDIO_S_FRAME_SIZE (AUDIO_S_RATE * OPUS_FRAME_MS / 1000 * 2)
#define OPUS_BUFF_SIZE (4*1024)

int joyinside_cloud_is_conneced()
{
    if (__global_cloud && __global_cloud->status == JOYINSIDE_AI_CLOUD_STATE_CONNECT_SUCCESS) {
        return 1;
    }
    return 0;
}

static void joyinside_cloud_send_task(void *arg)
{
#ifndef CONFIG_USE_US673_UART_CODEC
    int16_t *buff = NULL;
    OpusEncoder *encoder = NULL;
#endif
    unsigned char* opus_buff =  NULL;

    joyinside_log_info("start ws audio send task.");
#ifndef CONFIG_USE_US673_UART_CODEC
    buff = (int16_t *)heap_caps_malloc(AUDIO_S_FRAME_SIZE, MALLOC_CAP_SPIRAM);
    if (!buff) {
        joyinside_log_err("OOM at alloc send buffer.");
        goto joyinside_cloud_send_task_end;
    }
#endif

    opus_buff = (unsigned char *)heap_caps_malloc(OPUS_BUFF_SIZE, MALLOC_CAP_SPIRAM);
    if (!opus_buff) {
        joyinside_log_err("OOM at alloc opus buff.");
        goto joyinside_cloud_send_task_end;
    }

#ifndef CONFIG_USE_US673_UART_CODEC
    int err = 0;
    encoder = opus_encoder_create(AUDIO_S_RATE, AUDIO_S_CHANNEL, OPUS_APPLICATION_VOIP, &err);
    if (!encoder || err != OPUS_OK) {
        joyinside_log_err("Create opus encoder error: %d", err);
        goto joyinside_cloud_send_task_end;
    }

    opus_encoder_ctl(encoder, OPUS_SET_COMPLEXITY(5)); // 设置编码复杂度（0-10，默认10），适当降低
    opus_encoder_ctl(encoder, OPUS_SET_DTX(1)); // 启用非连续传输（DTX），静音时产生极少量数据
    opus_encoder_ctl(encoder, OPUS_SET_BITRATE(AUDIO_S_RATE));
    opus_encoder_ctl(encoder, OPUS_SET_EXPERT_FRAME_DURATION(OPUS_FRAMESIZE_60_MS));

    afe_audio_reset();
#endif

    int len = 0, olen = 0;
    while ( __global_cloud->running ) {
#ifdef CONFIG_USE_US673_UART_CODEC
        olen = cias_recv_encode_data(opus_buff, OPUS_BUFF_SIZE, 100);
        if (olen > 0) {
            if (audio_message_send(__global_cloud->ws_handler, __global_cloud->msg, opus_buff, (size_t)olen) < 0) {
                joyinside_log_err("audio_message_send error.");
            }
        }
#else
        afe_audio_event_wait();
        while (1) {
            memset(buff, 0x00, AUDIO_S_FRAME_SIZE);
            if (get_afe_data_size() < AUDIO_S_FRAME_SIZE) {
                //joyinside_log_debug(">>>>>> get_afe_data_size(): %d, frame_size: %d", get_afe_data_size(), AUDIO_S_FRAME_SIZE);
                break;
            }
            len = get_afe_audio((char *)buff, AUDIO_S_FRAME_SIZE, 60);//OPUS_FRAME_MS);
            //joyinside_log_debug(">>>>>> get afe audio %d", len);
            if ( len > 0 ) {
                olen = opus_encode(encoder, buff, AUDIO_S_FRAME_SIZE, opus_buff, OPUS_BUFF_SIZE);
                if (olen > 1) {
                    if (audio_message_send(__global_cloud->ws_handler, __global_cloud->msg, opus_buff, (size_t)olen) < 0) {
                        joyinside_log_err("audio_message_send error.");
                        break;
                    } else {
                        //Do nothing
                    }
                } else {
                    if (olen != 1) {
                        joyinside_log_err("opus encode error: %d(%d)", olen, len);
                    } else {
                        //Do nothing
                    }
                }
            } else {
                break;
            }
        }
        //joyinside_log_debug(">>>>>clear the afe event, wait the data.");
        afe_audio_event_clear();
#endif
    }

joyinside_cloud_send_task_end:
#ifndef CONFIG_USE_US673_UART_CODEC
    if (buff) {
        heap_caps_free(buff);
        buff = NULL;
    }
#endif

    if (opus_buff) {
        heap_caps_free(opus_buff);
        opus_buff = NULL;
    }

#ifndef CONFIG_USE_US673_UART_CODEC
    if (encoder) {
        opus_encoder_destroy(encoder);
    }
#endif

    __global_cloud->running = 0;
    //joyinside_cloud_disconnect(0);
    joyinside_mutex_lock(__global_cloud->mutex);
    //joyinside_ws_disconnect(__global_cloud->ws_handler);
    //__global_cloud->ws_handler = NULL;
    joyinside_mutex_unlock(__global_cloud->mutex);
    joyinside_log_info("ws audio send task stop.");
    vTaskDelete(NULL);
}

static void joyinside_cloud_process(void *arg)
{
    uint8_t *readbuf = NULL, *parse_ptr = NULL;
    char *uri = NULL;

    if ( !__global_cloud->ws_handler ) {
        uri = generate_cloud_uri();
        if (!uri) {
            joyinside_log_err("generate cloud uri is null.");
            joyinside_ai_cloud_set_status(JOYINSIDE_AI_CLOUD_STATUS_INFO_CHECK);
            goto joyinside_cloud_process_end;
        }
        joyinside_log_info("joyinside ai cloud uri(%p): %s", uri, uri);
    
        __global_cloud->ws_handler = joyinside_ws_default_connect(uri);
        if ( !__global_cloud->ws_handler ) {
            joyinside_log_err("joyinside_ws_default_connect err.");
            joyinside_ai_cloud_set_status(JOYINSIDE_AI_CLOUD_STATE_DISCONNECT);
            goto joyinside_cloud_process_end;
        }
    }

    __global_cloud->recv_audio_data_len = 0;

    joyinside_ai_cloud_set_status(JOYINSIDE_AI_CLOUD_STATE_CONNECT_SUCCESS);

    if (!__global_cloud->msg) {
         __global_cloud->msg =  audio_message_create(NULL);
         if ( !__global_cloud->msg ) {
            joyinside_log_err("Create audio message error.");
            goto joyinside_cloud_process_end;
        }
    } else {
        audio_message_reset(__global_cloud->msg);
    }   

    if (audio_init_event_send(__global_cloud->ws_handler, __global_cloud->msg) < 0 ) {
        joyinside_log_err("audio init send error.");
        goto joyinside_cloud_process_end;
    }

    __global_cloud->send_task_hander = 
        xTaskCreateStaticPinnedToCore(joyinside_cloud_send_task, "ai_send", 
            AI_SEND_TASK_STACK, NULL, 5, __global_cloud->send_stack, __global_cloud->send_tcb, 1);
    if ( !__global_cloud->send_task_hander ) {
        joyinside_log_err("xTaskCreateStaticPinnedToCore send stask error.");
        goto joyinside_cloud_process_end;
    }
    readbuf = (uint8_t *)heap_caps_malloc(WS_READ_BUF_LEN, MALLOC_CAP_SPIRAM);
    if (!readbuf) {
        joyinside_log_err("OOM at alloc ws read buffer.");
        goto joyinside_cloud_process_end;
    }
    int ret = 0, buf_ptr = 0;
    while ( __global_cloud->running ) {
        //joyinside_log_debug(">>>>>>>>>.read the data.");
        ret = joyinside_ws_read(__global_cloud->ws_handler, readbuf + buf_ptr, WS_READ_BUF_LEN - buf_ptr, 1000);
        if ( ret == 0 ) { //busy
            continue;
        } else if (ret < 0) {
            joyinside_log_err("ws read err.\n");
            break; 
        }
        readbuf[ret] = '\0';
        //printf("readbuf: %s\n", readbuf);
        //joyinside_log_debug(">>>>recv(%d) .....", ret);
        buf_ptr += ret;
        while (1) {
            cJSON *root_obj = cJSON_ParseWithOpts((const char *)readbuf, (const char **)&parse_ptr, 1);
            if (root_obj) {
                cloud_recv_process(root_obj);
                buf_ptr -= (parse_ptr - readbuf);
                //joyinside_log_debug("<<<<<<buf_ptr = %d\n", buf_ptr);
                if (buf_ptr > 0) {
                    memmove(readbuf, parse_ptr, buf_ptr);
                } else {
                    //joyinside_log_debug(">>>>> data all process.");
                    break;
                }                    
            } else {
                if (buf_ptr == WS_READ_BUF_LEN) {
                    buf_ptr = 0;
                }
                joyinside_log_debug(">>>>> Parse json str is't json");
                break;
            }
        }
        //joyinside_log_debug(">>>>recv(%d) end.....", ret);
        //if (cJSON *root = cJSON_Parse(readbuf, );)
    }
    joyinside_log_info("Process end, to stop the process task.");

    audio_finish_event_send(__global_cloud->ws_handler, __global_cloud->msg);

joyinside_cloud_process_end:

    __global_cloud->running = 0;
    
    joyinside_log_debug(">>>>>>>>>>> stop process ");
    while (__global_cloud->send_task_hander && eTaskGetState(__global_cloud->send_task_hander) != eDeleted) {
        vTaskDelay(pdMS_TO_TICKS(100)); // 延迟一段时间，避免频繁查询
    }
    __global_cloud->send_task_hander = NULL;
    joyinside_log_debug(">>>>>>>>>>> process end to disconnect the ws connect");
    
    joyinside_mutex_lock(__global_cloud->mutex);
    joyinside_ws_disconnect(__global_cloud->ws_handler);
    __global_cloud->ws_handler = NULL;
    joyinside_mutex_unlock(__global_cloud->mutex);


    joyinside_ai_cloud_set_status(JOYINSIDE_AI_CLOUD_STATE_DISCONNECT);

    
    if (uri) {
        free(uri);
        uri = NULL;
    }
    __global_cloud->process_task_hander = NULL;
    vTaskDelete(NULL);
}

int joyinside_cloud_connect()
{
    int ret = 0;
    if (!__global_cloud->process_task_hander) {
        joyinside_log_warn("stat create the joyinside process task.");

        if (strlen(__global_cloud->accesskey_id) == 0) {
            if ((get_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_ID, 
                __global_cloud->accesskey_id, sizeof(__global_cloud->accesskey_id)) != JOYINSIDE_OK) &&
                (strlen(__global_cloud->accesskey_id) == 0)) {
                joyinside_log_err("Get acceskey_id failed.");
                return JOYINSIDE_ERR_FAIL;
            }
        }

        if (strlen(__global_cloud->accesskey_secert) == 0) {
            if ((get_info_by_key(JOYINSIDE_KV_JOYINSIDE_ACCESSKEY_SECERT, 
                    __global_cloud->accesskey_secert, sizeof(__global_cloud->accesskey_secert)) != JOYINSIDE_OK) &&
                (strlen(__global_cloud->accesskey_secert) == 0)) {
                joyinside_log_err("Get accesskey_secert failed.");
                return JOYINSIDE_ERR_FAIL;
            }
        }

        if (strlen(__global_cloud->botid) == 0) {
            if ((get_info_by_key(JOYINSIDE_KV_JOYINSIDE_BOTID, 
                    __global_cloud->botid, sizeof(__global_cloud->botid)) != JOYINSIDE_OK) &&
                (strlen(__global_cloud->botid) == 0)){
                joyinside_log_err("Get botid failed.");
                return JOYINSIDE_ERR_FAIL;
            }
        }

        if (strlen(__global_cloud->device_token) == 0) {
            if ((get_info_by_key(JOYINSIDE_KV_DEVICETOKEN, 
                    __global_cloud->device_token, sizeof(__global_cloud->device_token)) != JOYINSIDE_OK) &&
                (strlen(__global_cloud->device_token) == 0)){
                joyinside_log_err("Get device_token failed.");
                return JOYINSIDE_ERR_FAIL;
            }
        }

        __global_cloud->running = 1;
        
        __global_cloud->process_task_hander = 
            xTaskCreateStaticPinnedToCore(joyinside_cloud_process, "ai_cloud", 
                AI_PROCESS_TASK_STACK, NULL, 10, __global_cloud->process_stack, __global_cloud->process_tcb, 1);
        if (!__global_cloud->process_task_hander) {
            __global_cloud->process_task_hander = NULL;
            joyinside_log_err("ai cloud task create failed = %d\n", errno);
            ret = JOYINSIDE_ERR_FAIL;
        } else {
            joyinside_ai_cloud_set_status(JOYINSIDE_AI_CLOUD_STATE_START_CONNECT);
        }
        #if 0
        ret = xTaskCreate(joyinside_cloud_process, "ai_cloud", 12*1024, NULL, 10, &__global_cloud->process_task_hander);
        if (ret != pdPASS) {
            __global_cloud->process_task_hander = NULL;
            joyinside_log_err("ai cloud task create failed = %d\n", errno);
            ret = JOYINSIDE_ERR_FAIL;
        } else {
            joyinside_ai_cloud_set_status(JOYINSIDE_AI_CLOUD_STATE_START_CONNECT);
        }
        #endif
    } else {
        joyinside_log_warn("alread connect joyinside cloud.");
        //audio_interrupt_send(__global_cloud->ws_handler, __global_cloud->msg);
        joyinside_interrupt_talk();
        //audio_finish_event_send(__global_cloud->ws_handler, __global_cloud->msg);
        //audio_message_reset(__global_cloud->msg);
    }
    return ret;
}

void joyinside_interrupt_talk()
{
    if (__global_cloud && __global_cloud->ws_handler && __global_cloud->msg) {
        audio_interrupt_send(__global_cloud->ws_handler, __global_cloud->msg);
    }
    return;
}
