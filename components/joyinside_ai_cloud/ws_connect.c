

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

#include "esp_board_init.h"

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

#ifdef USE_OPUS_ENCODE
#include "opus.h"
#endif


#include "afe.h"
#include "cJSON.h"

#define DEFAULT_BOTID "0ccbf5a68770450e98798e429b8d1f74\0"
#define DEFAULT_UID "ABCD1234\0"
#define JOYINSIDE_CLOUD_URI "wss://joyinside.jd.com/soulmate/voiceCall/v4\0"

int get_botid(char *buf, int len)
{
    if (!buf || len <= 0) {
        return JOYINSIDE_ERR_INVALID_ARG;
    }
    int rlen = len;
    if (joyinside_kv_get("botid", buf, &rlen) == 0) {
        return JOYINSIDE_OK;
    }
    return JOYINSIDE_ERR_FAIL;
    //return DEFAULT_BOTID;
}

static char *get_did()
{
    return "JDTest01";
}

char *get_uid()
{
    return DEFAULT_UID;
}

enum {
    JOYINSIDE_CLOUD_INIT,
    JOYINSIDE_CLOUD_STATE_START,
    JOYINSIDE_CLOUD_STATE_START_GET_BOTID,
    JOYINSIDE_CLOUD_STATE_GET_BOTIDING,
    JOYINSIDE_CLOUD_STATE_GET_BOTID_SUCCESS,
    JOYINSIDE_CLOUD_STATE_GET_BOTID_FAILED,
    JOYINSIDE_CLOUD_STATE_CONNETING,
    JOYINSIDE_CLOUD_STATE_CONNECT_SUCCESS,
    JOYINSIDE_CLOUD_STATE_DISCONNECT,
};

struct joyinside_cloud {

    char botid[33];

    int status;
    int running;
    void *ws_handler;
    joyinside_timer_t *timer;
    TaskHandle_t ws_task_hander;
    int retry_count;
    audio_message_t *msg;

    uint8_t *recv_audio_data;
    int recv_audio_data_len;
};

#define AUDIO_CACHE_SIZE (16*1024*5) //5s * 16K

typedef struct joyinside_cloud joyinside_cloud_t;

joyinside_cloud_t *__global_cloud = NULL;

//-============got bot id from cloud

static int request_botid_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    int ret = 0;
    printf("get botid recv: %s\n", buf);
    //{"state":"SUCCESS","code":"0000","data":"b44feb8d4a0445daa08635b6cc06d55f"}
    cJSON *root_obj = cJSON_Parse((char *)buf);
    if (!root_obj) {
        ret = -1;
        goto request_botid_cb_end;
    }
    cJSON *state_obj = cJSON_GetObjectItem(root_obj, "state");
    if (!state_obj || !cJSON_IsString(state_obj) || state_obj->valuestring == NULL || 
        (strncmp(state_obj->valuestring, "SUCCESS", strlen(state_obj->valuestring)) != 0)) {
        ret = -1;
        goto request_botid_cb_end;
    }
    cJSON *botid_obj = cJSON_GetObjectItem(root_obj, "data");
    if (!botid_obj || !cJSON_IsString(botid_obj) || botid_obj->valuestring == NULL) {
        ret = -1;
        goto request_botid_cb_end;
    }
    memset(__global_cloud->botid, 0x00, sizeof(__global_cloud->botid));
    strncpy(__global_cloud->botid, botid_obj->valuestring, sizeof(__global_cloud->botid)-1);

    //joyinside_kv_set("botid", __global_cloud->botid, sizeof(__global_cloud->botid));

request_botid_cb_end:
    if (root_obj) {
        cJSON_Delete(root_obj);
    }
    if (ret == 0) {
        __global_cloud->status = JOYINSIDE_CLOUD_STATE_GET_BOTID_SUCCESS;
    } else {
        __global_cloud->status = JOYINSIDE_CLOUD_STATE_GET_BOTID_FAILED;
    }
    return len;
}

static int get_token_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    printf("get token recv: %s\n", buf);
    int ret = 0;
    char *header = NULL,  *request_json = NULL;
    cJSON *root_obj = cJSON_Parse((char *)buf);
    if (!root_obj) {
        joyinside_log_err("Response joyinside cloud token ins't Json.");
        ret = -1;
        goto get_token_cb_end;
    }
    cJSON *token_obj = cJSON_GetObjectItem(root_obj, "accessToken");
    if (!token_obj || !cJSON_IsString(token_obj) || !token_obj->valuestring) {
        joyinside_log_err("Response joyinside cloud token not find the accessToken.");
        ret = -1;
        goto get_token_cb_end;
    }
    
    header = malloc(1024);
    if (!header) {
        joyinside_log_err("OOM at alloc request botid header.");
        ret = -1;
        goto get_token_cb_end;
    }
    memset(header, 0x00, 1024);

    request_json = malloc(1024);
    if (!request_json) {
        joyinside_log_err("OOM at alloc request botid header.");
        ret = -1;
        goto get_token_cb_end;
    }
    memset(request_json, 0x00, 1024);

    snprintf(header, 1024, 
            "Authorization: Bearer %s\r\n"
            "Content-Type: application/json; charset=utf-8", token_obj->valuestring);

    snprintf(request_json, 1024,
            "{\"appId\": \"%s\",\"deviceId\":\"%s\","
             "\"type\":\"APP_ROBOT\",\"vendorId\":\"%s\","
             "\"name\":\"jd_test\"}", APPID, (char *)param, VENDID);

    printf("reqeuest json: %s\n", request_json);

#define DEVICE_REGISTER "https://joyinside.jd.com/device/register"
    
    ret = joyinside_http_post(DEVICE_REGISTER, 0, header, request_json, strlen(request_json), request_botid_cb, NULL);

get_token_cb_end:
    if (header) {
        free(header);
    }
    if (request_json) {
        free(request_json);
    }
    cJSON_Delete(root_obj);
    if (ret < 0) {
      __global_cloud->status = JOYINSIDE_CLOUD_STATE_GET_BOTID_FAILED;
    }
    return len;
}

int request_token(char *did)
{
    joyinside_log_debug(">>>get token did: %s", did);

    char *buf = malloc(1024);
    char timestamp_str[32] = {0x00};
    char nonce[33] = {0x00};
    char sign[33] = {0x00};

    joyinside_timestamp_ms_str(timestamp_str);
    joyinside_random_string(nonce, sizeof(nonce)-1);

    int ret = joyinside_cloud_signature(ACCESSKEY_ID, ACCESSKEY_SECRET, nonce, timestamp_str, NULL, sign);
    if ( ret != 0) {
        joyinside_log_debug("joyinside_cloud_signature error %d.", ret);
    }

    snprintf(buf, 1024,
        "{\"accessVersion\":\"V2\",\"accessTimestamp\":\"%s\","
        "\"accessNonce\":\"%s\",\"accessKeyId\":\"%s\",\"accessSign\":\"%s\","
        "\"vendorId\":\"%s\"}",
        timestamp_str, nonce, ACCESSKEY_ID, sign, VENDID);

#define GET_TOKEN_URL "https://joyinside.jd.com/auth/getToken"
#define GET_TOKEN_HEADER "Content-Type: application/json"
    
    ret = joyinside_http_post(GET_TOKEN_URL, 0, GET_TOKEN_HEADER, buf, strlen(buf), get_token_cb, (void *)did);
    free(buf);
    return ret;
}

#define _PING_INTERVAL 30

static void ai_timer_reset()
{
    if (__global_cloud->status != JOYINSIDE_CLOUD_STATE_CONNECT_SUCCESS) {
        joyinside_log_debug("waint connect retry_count: %d.", __global_cloud->retry_count);
        uint64_t delay = (__global_cloud->retry_count * 5 > 60) ? 60 : (__global_cloud->retry_count * 5);
        joyinside_log_debug(">>>delay(%lld)s to connet cloud.", delay);
        joyinside_timer_reset(__global_cloud->timer, delay*1000);
        __global_cloud->retry_count ++;
    }
    #if 0 
    if (__global_cloud->retry_count++ <= 0) {
    //TBD. check the wifi connect
        __global_cloud->status = JOYINSIDE_CLOUD_STATE_CONNETING;
    } else {
        
        //__global_cloud->status = JOYINSIDE_CLOUD_INIT;
    }
    #endif
}

static void ws_status_timer_cb(joyinside_timer_t *timer, void *params)
{
    joyinside_log_info("ws timer meminfo: free(%u %u), largets(%u), stack(%u).",
            heap_caps_get_free_size(MALLOC_CAP_8BIT), esp_get_free_heap_size(),
            heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
            uxTaskGetStackHighWaterMark(NULL));

    int ret = 0;
    joyinside_log_debug(">> cloud status: %d.", __global_cloud->status);
    switch( __global_cloud->status ) {
        case JOYINSIDE_CLOUD_STATE_CONNECT_SUCCESS:
        #if 0
            ret = joyinside_ws_send_ping_frame(__global_cloud->ws_handler, 3000);
        #endif
            ret = audio_ping_send(__global_cloud->ws_handler, __global_cloud->msg);
            if ( ret != 0 ) {
                joyinside_log_err("send ping error: %d", ret);
                __global_cloud->status = JOYINSIDE_CLOUD_STATE_DISCONNECT;
            }
            joyinside_log_debug("send ping %s", ret?"failed":"success");
            joyinside_timer_reset(__global_cloud->timer, _PING_INTERVAL * 1000);
            break;
        default:
            __global_cloud->status = JOYINSIDE_CLOUD_STATE_START;
            //ai_timer_reset();
            break;
    }
}

static void ai_cloud_disconnect()
{
    joyinside_log_debug(">>>>>>> ai cloud disconnect.");

    if (__global_cloud->ws_handler) {
        joyinside_ws_disconnect(__global_cloud->ws_handler);
        __global_cloud->ws_handler = NULL;
    }
    set_talk_status(0);
    //joyinside_timer_reset(__global_cloud->timer, 3000); //3s retry
    ai_timer_reset();
    __global_cloud->status = JOYINSIDE_CLOUD_INIT;
}

void joyinside_cloud_deinit()
{
    __global_cloud->running = 0;
    joyinside_log_info("Joyinisde cloud deinit.");
    ai_cloud_disconnect();
    audio_message_free(__global_cloud->msg);
    if (__global_cloud->recv_audio_data) {
        heap_caps_free(__global_cloud->recv_audio_data);
    }
    free(__global_cloud);
}

void ai_cloud_task(void *);

int joyinside_cloud_init()
{
    if ( !__global_cloud) {
        __global_cloud = (joyinside_cloud_t *)malloc(sizeof(joyinside_cloud_t));
        if (!__global_cloud) {
            joyinside_log_err("OOM at alloc joyinside cloud handler");
            return JOYINSIDE_ERR_NO_MEM;
        }
        memset(__global_cloud, 0x00, sizeof(joyinside_cloud_t));
    }

    if (!__global_cloud->timer) {
        __global_cloud->timer = 
            joyinside_timer_create("ws_timer", 0, ws_status_timer_cb, NULL);
        if (!__global_cloud->timer) {
            joyinside_log_err("timer create failed.\n");
            joyinside_cloud_deinit();
            return JOYINSIDE_ERR_FAIL;
        }
    }

    if (!__global_cloud->msg) {
        char did[10] = {0x00}; 
        int len = 10;
        joyinside_kv_get("did", did, &len);
        __global_cloud->msg = audio_message_create(did);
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

    __global_cloud->running = 1;

    if ( !__global_cloud->ws_task_hander ) {
        int ret = xTaskCreate(ai_cloud_task, "ai_cloud", 4096, NULL, 16, &__global_cloud->ws_task_hander);
        if (ret != pdPASS) {
            __global_cloud->ws_task_hander = NULL;
            joyinside_log_err("ai cloud task create failed = %d\n", errno);
            joyinside_cloud_deinit();
            return JOYINSIDE_ERR_FAIL;
        }
    }
    joyinside_log_info("joyinside ai cloud init success.");
    __global_cloud->status = JOYINSIDE_CLOUD_INIT;
    return 0;    
}

static char *generate_cloud_uri()
{
    char access_sign[33] = {0x00};
    char *uri_params = ws_generate_auth_params(ACCESSKEY_ID, ACCESSKEY_SECRET, __global_cloud->botid, CLOUD_VERSION, access_sign);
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

static void ai_cloud_connect()
{
    char *uri = generate_cloud_uri();
    void *ws_ctx = joyinside_ws_default_connect(uri);
    
    if ( !ws_ctx ) {
        joyinside_log_err("joyinside_ws_default_connect err.");
        __global_cloud->status = JOYINSIDE_CLOUD_STATE_DISCONNECT;
        free(uri);
        return;
    }
    __global_cloud->ws_handler = ws_ctx;
    joyinside_log_info("joyinside cloud connect success.");
    __global_cloud->status = JOYINSIDE_CLOUD_STATE_CONNECT_SUCCESS;
    free(uri);
    return;
}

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
    #define AUDIO_DECODE_SIZE (1024*8)
    unsigned char *buff = (unsigned char *)heap_caps_malloc(AUDIO_DECODE_SIZE, MALLOC_CAP_SPIRAM);
    if (!buff) {
        joyinside_log_err("OOM at alloc decode buffer int PSRAM.");
        return;
    }
    memset(buff, 0x00, AUDIO_DECODE_SIZE);
    int slen = strlen(audioBase64->valuestring);
    size_t dlen = 0;
    //joyinside_log_debug(">>>Start decode src len = %d", slen);
    int ret = mbedtls_base64_decode(buff, AUDIO_DECODE_SIZE, &dlen, 
            (const unsigned char *)audioBase64->valuestring, slen); 
    //joyinside_log_debug(">>>end decode dst len: %d", dlen);
    joyinside_player_play_pcm(buff, dlen);
    //Save the audio in mem
    //if (ret == 0) {
        //joyinside_log_debug(">>>>> decode result: %d, audio len: %d", ret, dlen);
    if ((dlen + __global_cloud->recv_audio_data_len) < AUDIO_CACHE_SIZE) {
        memcpy(__global_cloud->recv_audio_data + __global_cloud->recv_audio_data_len, buff, dlen);
        __global_cloud->recv_audio_data_len += dlen;
    }
    //}
    cJSON *finish_obj = cJSON_GetObjectItem(audio_obj, "finish");
    if (finish_obj && cJSON_IsBool(finish_obj) && cJSON_IsTrue(finish_obj)) {
        joyinside_log_debug(">>>>play the recv audio %d.", __global_cloud->recv_audio_data_len);
        //joyinside_player_play_pcm(__global_cloud->recv_audio_data, __global_cloud->recv_audio_data_len);
        __global_cloud->recv_audio_data_len = 0;
    }

    heap_caps_free(buff);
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
    set_talk_status(0);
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
        printf("event: %s\n", cJSON_Print(root));
        cJSON *eventType_obj = cJSON_GetObjectItem(content_obj, "eventType");
        if (!eventType_obj || !cJSON_IsString(eventType_obj) || eventType_obj->valuestring == NULL) {
            joyinside_log_debug("Not find eventType.");
            goto audio_process_end;
        }
        if ((strlen("TTS_COMPLETE") == strlen(eventType_obj->valuestring)) &&
            (strncmp( eventType_obj->valuestring, "TTS_COMPLETE", strlen(eventType_obj->valuestring)) == 0)) {
            tts_complete_event(NULL);
        } else {
            //joyinside_log_debug(">>>>>This isn't TTS_COMPLETE");
        }
    } else {
        printf("event: %s\n", cJSON_Print(root));
    }

audio_process_end:
    

    if (root) {
        cJSON_Delete(root);
    }
}

enum {
    AUDIO_STATUS_START,
    AUDIO_STATUS_PLAY,
    AUDIO_STATUS_STOP,
};

#define WS_READ_BUF_LEN (1024*4)
#define WS_WRITE_BUF_LEN (1024*2)

#define OPUS_FRAME_MS 40
#define AUDIO_S_RATE 16000
#define AUDIO_S_CHANNEL 1
#define AUDIO_S_BIT 16

#ifdef USE_OPUS_ENCODE
#define AUDIO_S_FRAME_SIZE (AUDIO_S_RATE * OPUS_FRAME_MS / 1000 * (AUDIO_S_BIT / 8))
#else
#define AUDIO_S_FRAME_SIZE (AUDIO_S_RATE * OPUS_FRAME_MS / 1000 * (AUDIO_S_BIT / 8) * 10) //10f
#endif

static void ai_cloud_send_task(void *)
{
    joyinside_log_info("start ws audio send task.");
    int16_t *buff = (int16_t *)heap_caps_malloc(AUDIO_S_FRAME_SIZE, MALLOC_CAP_SPIRAM);
    if (!buff) {
        joyinside_log_err("OOM at alloc send buffer.");
        return;
    }

#ifdef USE_OPUS_ENCODE
    unsigned char* opus_buff = (opus_int16 *)heap_caps_malloc(AUDIO_S_FRAME_SIZE, MALLOC_CAP_SPIRAM);
    if (!opus_buff) {
        free(buff);
        return;
    }

    int err = 0;
    OpusEncoder *encoder = opus_encoder_create(AUDIO_S_RATE, AUDIO_S_CHANNEL, OPUS_APPLICATION_VOIP, &err);
    if (!encoder || err != OPUS_OK) {
        joyinside_log_err("Create opus encoder error: %d", err);
        return;
    }
#endif

    int len = 0;
    int status = AUDIO_STATUS_START;
    while ( __global_cloud->running && __global_cloud->status == JOYINSIDE_CLOUD_STATE_CONNECT_SUCCESS ) {
        memset(buff, 0x00, AUDIO_S_FRAME_SIZE);
        len = get_afe_auido((char *)buff, AUDIO_S_FRAME_SIZE, OPUS_FRAME_MS);
        //joyinside_log_debug(">>>>>> get afe audio %d", len);
        if ( len > 0 ) {
#ifdef USE_OPUS_ENCODE
            len = opus_encode(encoder, buff, len, opus_buff, AUDIO_S_FRAME_SIZE);
            if (len > 1) {
                if (audio_message_send(__global_cloud->ws_handler, __global_cloud->msg, opus_buff, (size_t)len) < 0) {
                    break;
                }

            }
#else
            if (audio_message_send(__global_cloud->ws_handler, __global_cloud->msg, (uint8_t *)buff, (size_t)len) < 0) {
                break;
            }
#endif
            if (status == AUDIO_STATUS_START && get_talk_status()) {
                joyinside_log_debug("Audio start.\n");
                audio_message_reset(__global_cloud->msg);
                audio_init_event_send(__global_cloud->ws_handler, __global_cloud->msg);
            }
            status = AUDIO_STATUS_PLAY;
         } else {
            if (status >= AUDIO_STATUS_PLAY && !get_talk_status()) {
                audio_finish_event_send(__global_cloud->ws_handler, __global_cloud->msg);
                status = AUDIO_STATUS_START;
                //joyinside_player_stop();
            }
         }
    }

    if (buff) {
        heap_caps_free(buff);
        buff = NULL;
    }
#ifdef USE_OPUS_ENCODE
    if (encoder) {
        opus_encoder_destroy(encoder);
    }
#endif
    joyinside_log_info("ws audio send task stop.");
    __global_cloud->status = JOYINSIDE_CLOUD_STATE_DISCONNECT;
    vTaskDelete(NULL);
}

static void ai_cloud_process()
{ 
#ifdef USE_OPUS_ENCODE
#define AI_SEND_TASK_STACK (32*1024)
#else
#define AI_SEND_TASK_STACK (8*1024)
#endif

    uint8_t *readbuf = NULL;
    StaticTask_t *tcb = NULL;
    StackType_t *stack = (StackType_t *)heap_caps_malloc(
                                AI_SEND_TASK_STACK * sizeof(StackType_t) + sizeof(StaticTask_t),
                                MALLOC_CAP_SPIRAM);
    if (!stack) {
        joyinside_log_err("OOM at alloc joyinside send stack.");
        goto ai_process_end;
    }
    //StaticTask_t *tcb = (StaticTask_t *)((uint8_t *)stack + (AI_SEND_TASK_STACK * sizeof(StackType_t)));

    tcb = (StaticTask_t *)malloc(sizeof(StaticTask_t));
    if (!tcb) {
        joyinside_log_err("OOM at alloc joyinside send tcp.");
        goto ai_process_end;
    }

    readbuf = (uint8_t *)heap_caps_malloc(WS_READ_BUF_LEN, MALLOC_CAP_SPIRAM);
    if (!readbuf) {
        joyinside_log_err("OOM at alloc ws read buffer.");
        goto ai_process_end;
    }
  
    //int ret = xTaskCreate(ai_cloud_send_task, "ai_send", 20*1024, NULL, 3, NULL);
    TaskHandle_t th = xTaskCreateStatic(ai_cloud_send_task, "ai_send", AI_SEND_TASK_STACK, NULL, 3, stack, tcb);
    if (th == NULL) {
        joyinside_log_err("Create joyinside cloud send task error.");
        goto ai_process_end;
    }    

    int buf_ptr = 0, ret;
    uint8_t *parse_ptr = NULL;
    while ( __global_cloud->running && 
        __global_cloud->status == JOYINSIDE_CLOUD_STATE_CONNECT_SUCCESS ) {
        ret = joyinside_ws_read(__global_cloud->ws_handler, readbuf + buf_ptr, WS_READ_BUF_LEN - buf_ptr, 200);
        if (ret == 0 || ret == 1) {
            //joyinside_log_debug(">>>ws read time out or ctrol frame, %d", ret);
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
                    break;
                }                    
            } else {
                break;
            }
        }
            //joyinside_log_debug(">>>>recv(%d) end.....", ret);
            //if (cJSON *root = cJSON_Parse(readbuf, );)
    }

ai_process_end:

    if (readbuf) {
        heap_caps_free(readbuf);
        readbuf = NULL;
    }
    if (tcb) {
        free(tcb);
        tcb = NULL;
    }
    if (stack) {
        heap_caps_free(stack);
        stack = NULL;
    }

    joyinside_log_info("Joyinside cloud process task end.");
    __global_cloud->status = JOYINSIDE_CLOUD_STATE_DISCONNECT;
    return;
#if 0

    fd_set read_fds, write_fds, except_fds;
    int max_fd = -1;
    struct timeval timeout;
    int status = AUDIO_STATUS_START;
    int i, ret, len;
    uint8_t *readbuf = (uint8_t *)heap_caps_malloc(WS_READ_BUF_LEN+WS_WRITE_BUF_LEN, MALLOC_CAP_SPIRAM);
    if (!readbuf) {
        joyinside_log_err("OOM at alloc ws read buffer.");
        return;
    }
    uint8_t *writebuf = readbuf + WS_READ_BUF_LEN;
    while ( __global_cloud->running ) {
        // 初始化文件描述符集合
        FD_ZERO(&read_fds);
        FD_ZERO(&write_fds);
        FD_ZERO(&except_fds);
        
        // 设置超时时间
        timeout.tv_sec = 0;
        timeout.tv_usec = 200*1000; //200 msec
        
        FD_SET(fd, &read_fds);
        FD_SET(fd, &except_fds);
        
        len = get_afe_auido((char *)writebuf, WS_WRITE_BUF_LEN, 20);
        if ( len > 0 ) {
            
            FD_SET(fd, &write_fds);
            if (status == AUDIO_STATUS_START) {
                joyinside_log_debug("Audio start.\n");
                audio_message_reset(__global_cloud->msg);
                audio_init_event_send(__global_cloud->ws_handler, __global_cloud->msg);
            }
            status = AUDIO_STATUS_PLAY;
        } else {
            if (status >= AUDIO_STATUS_PLAY) {
                if (status ++ > 5) {
                    joyinside_log_debug("audio end.");
                    audio_finish_event_send(__global_cloud->ws_handler, __global_cloud->msg);
                    status = AUDIO_STATUS_START;
                    //joyinside_player_stop();
                }
            }
        }
 
        ret = select(fd + 1, &read_fds, &write_fds, &except_fds, &timeout);
        if (ret < 0) {
            joyinside_log_err("Select error: errno = %d", errno);
            continue;
        } else if (ret == 0) {
            // 超时，继续下一次循环
            //joyinside_log_debug("Select timeout");
            #if 0
            static int reset = 0;
            if (reset ++ > 10) {
                char *buf1 = malloc(1024);
                memset(buf1, 0x00, 1024);
                esp_audio_play((const int16_t *)buf1, 1024, 200/portTICK_PERIOD_MS);
                free(buf1);
            }
            #endif
            continue;
        }
        //joyinside_log_debug("select........");
           
        // 检查异常
        if (FD_ISSET(fd, &except_fds)) {
            joyinside_log_err("Socket %d exception", fd);
            break;
        }
            
        // 检查是否可读
        if (FD_ISSET(fd, &read_fds)) {
            ret = joyinside_ws_read(__global_cloud->ws_handler, readbuf, WS_READ_BUF_LEN, 3000);
            if (ret <= 0) {
                break; 
            } else if (ret == 1) {
                //control frame
                continue;
            }
            readbuf[ret] = '\0';
            //printf("readbuf: %s\n", readbuf);
            joyinside_log_debug(">>>>recv .....");
            cloud_recv_process((char *)readbuf);
            //printf("ws read(%d): %s\n", ret, (char *)readbuf);
        }
            
        // 检查是否可写
        if (FD_ISSET(fd, &write_fds)) {
            audio_message_send(__global_cloud->ws_handler, __global_cloud->msg, writebuf, (size_t)len);
        }
    }
    if (readbuf) {
        heap_caps_free(readbuf);
        readbuf = NULL;
    }
    __global_cloud->status == JOYINSIDE_CLOUD_STATE_DISCONNECT;
    return;
#endif
}

static void ai_cloud_check()
{
    if (__global_cloud->status == JOYINSIDE_CLOUD_STATE_CONNECT_SUCCESS) {
        return;
    }

    int ret = 0;
    if (strlen(__global_cloud->botid) <= 0) {
        ret = get_botid(__global_cloud->botid, sizeof(__global_cloud->botid));
        if (ret == JOYINSIDE_OK && (strlen(__global_cloud->botid) > 0)) {
            __global_cloud->status = JOYINSIDE_CLOUD_STATE_GET_BOTID_SUCCESS;
            return;
        }
    } else {
        joyinside_log_debug(">>>>>cloud check has the boitd, start to connect.");
        __global_cloud->status = JOYINSIDE_CLOUD_STATE_CONNETING;
        return;
    }
    __global_cloud->status = JOYINSIDE_CLOUD_STATE_START_GET_BOTID;
    return;
}

void ai_cloud_task(void *arg)
{
    while(__global_cloud->running)
    {
        //joyinside_log_debug(">>>>>>>>>ai cloud status: %d\n", __global_cloud->status);
        switch(__global_cloud->status) {
            case JOYINSIDE_CLOUD_STATE_START:
                ai_cloud_check();
                break;
            case JOYINSIDE_CLOUD_STATE_CONNECT_SUCCESS:
                __global_cloud->retry_count = 0;
                joyinside_timer_reset(__global_cloud->timer, _PING_INTERVAL * 1000);
                ai_cloud_process();
                break;
            case JOYINSIDE_CLOUD_STATE_START_GET_BOTID:
                request_token(get_did());
                break;
            case JOYINSIDE_CLOUD_STATE_GET_BOTIDING:
                vTaskDelay(500/portTICK_PERIOD_MS);
                break;
            case JOYINSIDE_CLOUD_STATE_GET_BOTID_SUCCESS:
                __global_cloud->status = JOYINSIDE_CLOUD_STATE_CONNETING;
                break;
            case JOYINSIDE_CLOUD_STATE_GET_BOTID_FAILED:
                //Start 
                joyinside_timer_reset(__global_cloud->timer, 3000);
                break;
            case JOYINSIDE_CLOUD_STATE_CONNETING:
                ai_cloud_connect();
                break;
            case JOYINSIDE_CLOUD_STATE_DISCONNECT:
                joyinside_log_debug(">>>Status is disconnect to process.\n");
                ai_cloud_disconnect();
                break;
            default:
                vTaskDelay(500/portTICK_PERIOD_MS);
                break;
        }
    }
    vTaskDelete(NULL);
}

int joyinside_cloud_is_conneced()
{
    if (__global_cloud && __global_cloud->status == JOYINSIDE_CLOUD_STATE_CONNECT_SUCCESS) {
        return 1;
    }
    return 0;
}

int joyinside_cloud_start_connect()
{
    if (__global_cloud->status == JOYINSIDE_CLOUD_INIT ||
        __global_cloud->status == JOYINSIDE_CLOUD_STATE_GET_BOTID_FAILED ||
        __global_cloud->status == JOYINSIDE_CLOUD_STATE_DISCONNECT) {
            __global_cloud->status = JOYINSIDE_CLOUD_STATE_START;
    }
    return 0;
}