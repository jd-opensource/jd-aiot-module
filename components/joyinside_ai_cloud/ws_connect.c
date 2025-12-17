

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

#include "joyinside_log.h"
#include "joyinside_err.h"

#include "joyinside_websocket.h"
#include "ws_params.h"

#include "audio_message.h"

#include "joyinside_timer.h"
#include "joyinside_player.h"

#include "esp_board_init.h"

#include "params.h"

#include "afe.h"

#include "cJSON.h"

#define DEFAULT_BOTID "0ccbf5a68770450e98798e429b8d1f74\0"
#define DEFAULT_UID "ABCD1234\0"
#define JOYINSIDE_CLOUD_URI "wss://joyinside.jd.com/soulmate/voiceCall/v4\0"

char *get_botid()
{
    return DEFAULT_BOTID;
}

char *get_uid()
{
    return DEFAULT_UID;
}

enum {
    JOYINSIDE_CLOUD_STATE_UNKNOWN,
    JOYINSIDE_CLOUD_STATE_INIT,
    JOYINSIDE_CLOUD_STATE_WAIT_CONNECT,
    JOYINSIDE_CLOUD_STATE_CONNETING,
    JOYINSIDE_CLOUD_STATE_CONNECT_SUCCESS,
    JOYINSIDE_CLOUD_STATE_DISCONNECT,
};

struct joyinside_cloud {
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

#define RECV_AUDIO_DATA (16*1024*60) //60s * 16K

typedef struct joyinside_cloud joyinside_cloud_t;

joyinside_cloud_t *__global_cloud = NULL;

// #include <freertos/freertos.h>
// #include <freertos/task.h>
// #include <esp_heap_caps.h>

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
            ret = joyinside_ws_send_ping_frame(__global_cloud->ws_handler, 3000);
            if ( ret <= 0 ) {
                joyinside_log_err("send ping error: %d", ret);
                __global_cloud->status = JOYINSIDE_CLOUD_STATE_DISCONNECT;
            }
            joyinside_log_debug("send ping ret: %d", ret);
            break;
        case JOYINSIDE_CLOUD_STATE_WAIT_CONNECT:
            __global_cloud->status = JOYINSIDE_CLOUD_STATE_CONNETING;
            break;
    }
}

static void ai_cloud_disconnect()
{
    if (__global_cloud->ws_handler) {
        joyinside_ws_disconnect(__global_cloud->ws_handler);
        __global_cloud->ws_handler = NULL;
    }
    __global_cloud->status = JOYINSIDE_CLOUD_STATE_WAIT_CONNECT;
}

void joyinside_cloud_deinit()
{
    __global_cloud->running = 0;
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
        __global_cloud->msg = audio_message_create(get_uid());
        if (!__global_cloud->msg) {
            joyinside_log_err("audio_message_create failed.\n");
            joyinside_cloud_deinit();
            return JOYINSIDE_ERR_FAIL;
        }
    }

    if (!__global_cloud->recv_audio_data) {
        __global_cloud->recv_audio_data = (uint8_t *)heap_caps_malloc(RECV_AUDIO_DATA, MALLOC_CAP_SPIRAM);
        if (!__global_cloud->recv_audio_data) {
            joyinside_log_err("OOM at alloc recv in PSRAM.");
            joyinside_cloud_deinit();
            return JOYINSIDE_ERR_FAIL;
        }
    }

    __global_cloud->running = 1;

    if ( !__global_cloud->ws_task_hander ) {
        int ret = xTaskCreate(ai_cloud_task, "ai_cloud", 4096, NULL, 1, NULL);
        if (ret != pdPASS) {
            //__global_cloud->ws_task_hander = NULL;
            joyinside_log_err("ai cloud task create failed = %d\n", errno);
            joyinside_cloud_deinit();
            return JOYINSIDE_ERR_FAIL;
        }
    }
    joyinside_log_info("joyinside ai cloud init success.");
    __global_cloud->status = JOYINSIDE_CLOUD_STATE_WAIT_CONNECT;
    return 0;    
}

static char *generate_cloud_uri()
{
    char access_sign[33] = {0x00};
    char *uri_params = ws_generate_auth_params(ACCESSKEY_ID, ACCESSKEY_SECRET, get_botid(), CLOUD_VERSION, access_sign);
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
        __global_cloud->status = JOYINSIDE_CLOUD_STATE_WAIT_CONNECT;
        free(uri);
        return;
    }
    __global_cloud->ws_handler = ws_ctx;
    joyinside_log_info("joyinside cloud connect success.");
    __global_cloud->status = JOYINSIDE_CLOUD_STATE_CONNECT_SUCCESS;
    free(uri);
    return;
}

char *__audio_play_buff = NULL;
int __audio_play_len = 0;
#define AUDIO_FRAM_SIZE 1024

static void audio_tts_process(cJSON *audio_obj)
{
    if (!audio_obj) {
        return;
    }
    if (!__audio_play_buff) {
        __audio_play_buff = heap_caps_malloc(AUDIO_FRAM_SIZE, MALLOC_CAP_SPIRAM);
        if (!__audio_play_buff) {
            joyinside_log_err("OOm at alloc __audio_play_buff(%d)", AUDIO_FRAM_SIZE);
            return;
        }
        __audio_play_len = 0;
    }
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
    //size_t dlen = joyinside_base64_decode_len(slen);
    //dlen = (dlen > AUDIO_DECODE_SIZE) ? (AUDIO_DECODE_SIZE) : dlen;
    size_t dlen = 0;
    //joyinside_base64_decode((unsigned char *)buff, dlen, (const unsigned char *)audioBase64->valuestring, slen);
    int ret = mbedtls_base64_decode(buff, AUDIO_DECODE_SIZE, &dlen, 
            (const unsigned char *)audioBase64->valuestring, slen);
    //printf("ret = %d, dlen = %d.\n", ret, dlen);
    //printf("base64: \n%s\n", audioBase64->valuestring);
    //joyinside_log_debug("play pcm data(%d)", dlen);
    #if 0
    int i;
    unsigned char *ptr = buff;
    while (ptr < (buff + dlen)) {
        if ((buff + dlen - ptr + __audio_play_len) < AUDIO_FRAM_SIZE ) {
            memcpy(__audio_play_buff+__audio_play_len, ptr, buff + dlen - ptr);
            __audio_play_len += buff + dlen - ptr;
            break;
        }
        memcpy(__audio_play_buff + __audio_play_len, ptr, AUDIO_FRAM_SIZE - __audio_play_len);
        joyinside_player_play_pcm(buff, AUDIO_FRAM_SIZE);
        ptr += (AUDIO_FRAM_SIZE - __audio_play_len);
        __audio_play_len = 0;
        memset(__audio_play_buff, 0x00, AUDIO_FRAM_SIZE);
    }
    #else
    //esp_audio_play((const int16_t *)buff, dlen, 120/portTICK_PERIOD_MS);
    joyinside_player_play_pcm(buff, dlen);
    #endif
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


    //

}


static void cloud_recv_process(char *json)
{
    cJSON *root = cJSON_Parse(json);
    if (!root) {
        goto audio_process_end;
    }
    cJSON *code = cJSON_GetObjectItem(root, "code");
    if (!code || !cJSON_IsNumber(code)) {
        joyinside_log_debug("Not find code.");
        goto audio_process_end;
    }
    if (code->valueint != 200) {
        joyinside_log_debug("code is't 200, it's: %d", code->valueint);
        goto audio_process_end;
    }

    cJSON *contentType = cJSON_GetObjectItem(root, "contentType");
    if (!contentType || !cJSON_IsString(contentType) || contentType->valuestring == NULL) {
        joyinside_log_debug("Not find contentType.");
        goto audio_process_end;
    }

    cJSON *content_obj = cJSON_GetObjectItem(root, "content");
    if (!content_obj || !cJSON_IsObject(content_obj)) {
        joyinside_log_debug("Not find content_obj.");
        goto audio_process_end;
    }

    if (strncmp(contentType->valuestring, "TTS", strlen(contentType->valuestring)) == 0) {
        audio_tts_process(content_obj);
    } else if (strncmp(contentType->valuestring, "EVENT", strlen(contentType->valuestring)) == 0) {
        printf("event: %s\n", cJSON_Print(root));
        cJSON *eventType_obj = cJSON_GetObjectItem(root, "eventType");
        if (!eventType_obj) {
            joyinside_log_debug("Not find eventType.");
            goto audio_process_end;
        }
        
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

static void ai_cloud_process()
{   
    int fd = joyinside_ws_fd(__global_cloud->ws_handler);
    if (fd < 0) {
        __global_cloud->status = JOYINSIDE_CLOUD_STATE_DISCONNECT;
        return;
    }

    audio_init_event_send(__global_cloud->ws_handler, __global_cloud->msg);

    fd_set read_fds, write_fds, except_fds;
    int max_fd = -1;
    struct timeval timeout;
    int status = AUDIO_STATUS_START;
    int i, ret, len;
    #define WS_READ_BUF_LEN (1024*8)
    #define WS_WRITE_BUF_LEN (1024*2)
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
    //client error or closed.
    ai_cloud_disconnect();
    return;
}

static void ai_cloud_wait_connect()
{
    joyinside_log_debug("waint connect retry_count: %d.", __global_cloud->retry_count);
    if (__global_cloud->retry_count++ <= 0) {
    //TBD. check the wifi connect
        __global_cloud->status = JOYINSIDE_CLOUD_STATE_CONNETING;
    } else {
        uint64_t delay = (__global_cloud->retry_count * 5000 > 60000) ? 60000 : (__global_cloud->retry_count * 5000);
        joyinside_log_debug(">>>delay(%lld) to connet cloud.", delay);
        joyinside_timer_reset(__global_cloud->timer, delay);

        __global_cloud->status = JOYINSIDE_CLOUD_STATE_UNKNOWN;
    }
}

void ai_cloud_task(void *arg)
{
    while(__global_cloud->running)
    {
        //joyinside_log_debug(">>>>>>>>>ai cloud status: %d\n", __global_cloud->status);
        switch(__global_cloud->status) {
            case JOYINSIDE_CLOUD_STATE_CONNECT_SUCCESS:
                __global_cloud->retry_count = 0;
                ai_cloud_process();
                break;
            case JOYINSIDE_CLOUD_STATE_WAIT_CONNECT:
                ai_cloud_wait_connect();
                break;
            case JOYINSIDE_CLOUD_STATE_CONNETING:
                ai_cloud_connect();
                break;
            case JOYINSIDE_CLOUD_STATE_DISCONNECT:
                ai_cloud_disconnect();
                break;
            default:
                vTaskDelay(5000/portTICK_PERIOD_MS);
        }
    }
}
