#include "stdio.h"
#include "stdlib.h"
#include "joyinside_player.h"
#include <string.h>
#include <sys/stat.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "wav_decoder.h"
#include "freertos/queue.h"
#include "freertos/idf_additions.h"
#include "esp_heap_caps.h"

#include "joyinside_mutex.h"

//#include "freertos/ringbuf.h"

//#include <esp_err.h>
//#include "esp_board_init.h"
#include <dirent.h>

#include "joyinside_err.h"
#include "joyinside_log.h"

#include "joyinside_time.h"

#include "opus.h"
#include "ringbuf.h"
#include "board.h"

//#include "ring_buf.h"

#define CODEC_CHANNEL 2
#define CODEC_SAMPLE_RATE 16000
#define PLAY_FRAME_BIT 16
#define PLAY_FRAME_SIZE_MS 60
#define PLAY_FRAME_SIZE (CODEC_SAMPLE_RATE * PLAY_FRAME_SIZE_MS / 1000 * (PLAY_FRAME_BIT/8))

#define PLAY_FRAME_2S_SIZE (PLAY_FRAME_SIZE * (2*1000) / PLAY_FRAME_SIZE_MS)
#define PLAY_FRAME_500MS_SIZE (PLAY_FRAME_SIZE * (200) / PLAY_FRAME_SIZE_MS)

//#define PLAY_FRAME_SIZE 1024
//#define RINGBUF_MAX_SIZE (CODEC_SAMPLE_RATE * 4)  //4s data, 
#define RINGBUF_MAX_SIZE (PLAY_FRAME_SIZE * 2)

typedef enum {
    JOYINSIDE_WAV_PLAYER_IDLE = 0,
    JOYINSIDE_WAV_PLAYER_PLAY = 1,
    JOYINSIDE_WAV_PLAYER_PAUSE,
    JOYINSIDE_WAV_PLAYER_CONTINUE,
    JOYINSIDE_WAV_PLAYER_STOP,
}wav_player_state_t;

typedef struct
{
    int running;

    QueueHandle_t wav_queue;
    QueueHandle_t pcm_queue;
    //QueueHandle_t opus_decodec_queue;

    EventGroupHandle_t player_event;

    wav_player_state_t wav_player_state;

    StaticTask_t *pcm_tcb;
    StackType_t *pcm_stack;

    StaticTask_t *opus_tcb;
    StackType_t *opus_stack;

    TaskHandle_t pcm_task_handle;
    TaskHandle_t opus_task_handle;
    TaskHandle_t wav_task_handle;

    joyinside_mutex_t *pcm_write_mutex;

} joyinside_player_handle_t;

#define PCM_OUT_EVENT_ID (0x01 << 0)
#define WAV_OUT_EVENT_ID (0x01 << 1)
#define OPUS_OUT_EVENT_ID (0x01 << 2)
#define OPUS_IN_EVENT_ID (0x01 << 3)

static joyinside_player_handle_t *_g_player = NULL;

static void joyinside_stream_out_task(void *arg)
{
    int16_t* buffer = malloc(PLAY_FRAME_SIZE * sizeof(unsigned char));
    if (!buffer) {
        joyinside_log_err("OOM at alloc strem out task.");
        vTaskDelete(NULL);
        return;
    }

    while( _g_player->running ) {
        #if 0
        xEventGroupWaitBits(_g_player->player_event, 
                PCM_OUT_EVENT_ID, pdFALSE, pdFALSE, portMAX_DELAY);
        if (!_g_player->running) {
            break;
        }
        #endif
        memset(buffer, 0x00, PLAY_FRAME_SIZE);
        if (xQueueReceive(_g_player->pcm_queue, buffer, portMAX_DELAY) == pdPASS) {
            //joyinside_log_debug("LLLLLLLLLLLLLLLLL");
            board_output_data(buffer, PLAY_FRAME_SIZE);
        }
    }

#if 0
    int play = 0;
    while(_g_player->running {
        xEventGroupWaitBits(_g_player->player_event, 
                PCM_OUT_EVENT_ID, pdFALSE, pdFALSE, portMAX_DELAY);
        if (!_g_player->running) {
            break;
        }

        //if ((uxQueueMessagesWaiting(_g_player->pcm_queue) >= 5)) {
            while (uxQueueMessagesWaiting(_g_player->pcm_queue) > 0) {
                EventBits_t bits = xEventGroupGetBits(_g_player->player_event);
                if (!(bits & PCM_OUT_EVENT_ID) || !_g_player->running ) {
                    break;
                }
                memset(buffer, 0x00, PLAY_FRAME_SIZE);
                xQueueReceive(_g_player->pcm_queue, buffer, 0);
                board_output_data(buffer, PLAY_FRAME_SIZE);
                play = 0;
            }
        //} else {
            xEventGroupClearBits(_g_player->player_event, PCM_OUT_EVENT_ID);
        //}
    }
#endif
    free(buffer);
    vTaskDelete(NULL);
    return;
}

struct opus_data {
    int len;
    int index;
    uint8_t *data;
};

#if 0
static void joyinside_stream_opus_decoder_task(void *arg)
{
    int16_t* buffer = heap_caps_malloc(PLAY_FRAME_SIZE * sizeof(unsigned char), MALLOC_CAP_SPIRAM);
    if (!buffer) {
        joyinside_log_err("OOM at alloc stream out buffer.");
        vTaskDelete(NULL);
        return;
    }
    int errcode = 1;
    #define DECODEC_RATE 16000
    #define DECODE_CHANNEL 1

    //unsigned char *opus_buff = (unsigned char *)buffer + PLAY_FRAME_SIZE;
    struct opus_data *opus_data = NULL;

    //decoder
    OpusDecoder *decoder = opus_decoder_create(DECODEC_RATE, DECODE_CHANNEL, &errcode);
    if (!decoder || errcode != OPUS_OK) {
        joyinside_log_err("opus create decoder error.\n");
        goto opus_task_end;
    }
    opus_decoder_ctl(decoder, OPUS_SET_LSB_DEPTH(16));
    //opus_decoder_ctl(decoder, OPUS_SET_EXPERT_FRAME_DURATION(OPUS_FRAMESIZE_40_MS));

    OpusEncoder *encoder = opus_encoder_create(AUDIO_S_RATE, AUDIO_S_CHANNEL, OPUS_APPLICATION_VOIP, &err);
    if (!encoder || err != OPUS_OK) {
        joyinside_log_err("Create opus encoder error: %d", err);
        goto joyinside_cloud_send_task_end;
    }

    opus_encoder_ctl(encoder, OPUS_SET_COMPLEXITY(3)); // 设置编码复杂度（0-10，默认10），适当降低
    opus_encoder_ctl(encoder, OPUS_SET_DTX(1)); // 启用非连续传输（DTX），静音时产生极少量数据
    opus_encoder_ctl(encoder, OPUS_SET_BITRATE(AUDIO_S_RATE));
    opus_encoder_ctl(encoder, OPUS_SET_EXPERT_FRAME_DURATION(OPUS_FRAMESIZE_60_MS));


    int ret = 0;
    struct opus_header header = {0x00};
    int index = 0, read_head = 0;
    uint8_t *opus = NULL;
    while(_g_player->running) {
        xEventGroupWaitBits(_g_player->player_event, 
                OPUS_OUT_EVENT_ID | OPUS_IN_EVENT_ID, pdFALSE, pdFALSE, portMAX_DELAY);
        if (!_g_player->running) {
            break;
        }
        if (xQueueReceive(_g_player->opus_decodec_queue, &opus_data, pdMS_TO_TICKS(200)) == pdPASS) {
            memset(buffer, 0x00, PLAY_FRAME_SIZE);
            ret = opus_decode(decoder, opus_data->data, opus_data->len, buffer, PLAY_FRAME_SIZE, 0);
            if (ret > 0) {
                xQueueSend(_g_player->pcm_queue, buffer, pdMS_TO_TICKS(200));
                xEventGroupSetBits(_g_player->player_event, PCM_OUT_EVENT_ID);
            }
            free(opus_data);
            opus_data = NULL;
        } else {
            joyinside_log_warn(">>>Not the opus data, clear the event bits");
            xEventGroupClearBits(_g_player->player_event, OPUS_OUT_EVENT_ID);
        }
    }

opus_task_end:

    if (decoder) {
        opus_decoder_destroy(decoder);
    }

    if (buffer) {
        free(buffer);
    }
    vTaskDelete(NULL);
}
#endif

void joyinside_player_play_pcm(uint8_t *data, int len)
{
    if (!_g_player || !_g_player->pcm_queue) {
        return;
    }
    uint8_t *frame = data;
    do {
        if (xQueueSend(_g_player->pcm_queue, frame, pdMS_TO_TICKS(600)) != pdPASS) {
            joyinside_log_err("Can't send the pcm data to output, drop this frame.");
        }
        frame += PLAY_FRAME_SIZE;
    }   while ( frame < (data+len) );
    return;
}

extern void joyinside_player_pcm_reset();
static void joyinside_stream_play_wav_file_task(void *arg)
{
    char *filename = NULL;
    int channels = CODEC_CHANNEL, size = 0;
    int sample_rate = CODEC_SAMPLE_RATE;
    void *wav_decoder = NULL;

    unsigned char* buffer = malloc(PLAY_FRAME_SIZE * sizeof(unsigned char));
    if (!buffer) {
        joyinside_log_err("OOM at alloc file play buffer.\n");
        vTaskDelete(NULL);
        return;
    }
    joyinside_log_debug("_g_player->running in wav is %d", _g_player->running);
    while(_g_player->running) {
        
        if (xQueueReceive(_g_player->wav_queue, &filename, portMAX_DELAY) == pdPASS) {
            
            wav_decoder = wav_decoder_open(filename);
            if (wav_decoder == NULL) {
               joyinside_log_err("wav file(%s) open failed.\n", filename);
               continue;
            }
            
            channels = wav_decoder_get_channel(wav_decoder);
            sample_rate = wav_decoder_get_sample_rate(wav_decoder);
            joyinside_log_debug("start to play %s, channels:%d, sample rate:%d \n", filename, channels, sample_rate );
            
            _g_player->wav_player_state = JOYINSIDE_WAV_PLAYER_PLAY;
            //joyinside_player_audio_reset();
            xEventGroupClearBits(_g_player->player_event, OPUS_OUT_EVENT_ID);
            while (wav_decoder != NULL) {
                switch (_g_player->wav_player_state) {
                case JOYINSIDE_WAV_PLAYER_PLAY:
                case JOYINSIDE_WAV_PLAYER_CONTINUE:
                {
                    size = wav_decoder_run(wav_decoder, buffer, PLAY_FRAME_SIZE);
                    if (size < PLAY_FRAME_SIZE) {
                        memset(buffer + size, 0, PLAY_FRAME_SIZE - size);
                        wav_decoder_close(wav_decoder);
                        wav_decoder = NULL;
                    }
                    //xQueueSend(_g_player->pcm_queue, buffer, pdMS_TO_TICKS(2000));
                    joyinside_player_play_pcm(buffer, PLAY_FRAME_SIZE);
                    xEventGroupSetBits(_g_player->player_event, PCM_OUT_EVENT_ID);
                }
                break;
                case JOYINSIDE_WAV_PLAYER_STOP:
                    if (wav_decoder) {
                        wav_decoder_close(wav_decoder);
                        wav_decoder = NULL;
                    }
                    break;
                default:
                    vTaskDelay(pdMS_TO_TICKS(160));
                    break;
                }
            }
            xEventGroupSetBits(_g_player->player_event, OPUS_OUT_EVENT_ID);
            _g_player->wav_player_state = JOYINSIDE_WAV_PLAYER_IDLE;
        }
    }
    if (buffer) {
        free(buffer);
    }
    joyinside_log_info("Wav player task end.\n");
    vTaskDelete(NULL);
    return;
}

void joyinisde_player_deinit()
{
    if (!_g_player) {
        return;
    }
    _g_player->running = 0;

    if (_g_player->player_event) {
        xEventGroupSetBits(_g_player->player_event, OPUS_OUT_EVENT_ID);
        xEventGroupSetBits(_g_player->player_event, WAV_OUT_EVENT_ID);
        xEventGroupSetBits(_g_player->player_event, PCM_OUT_EVENT_ID);
    }

    #if 0
    while (_g_player->opus_task_handle && 
            eTaskGetState(_g_player->opus_task_handle) != eDeleted) {
        vTaskDelay(pdMS_TO_TICKS(200)); // 延迟一段时间，避免频繁查询
    }
    #endif

    while (_g_player->wav_task_handle && 
            eTaskGetState(_g_player->wav_task_handle) != eDeleted) {
        vTaskDelay(pdMS_TO_TICKS(200)); // 延迟一段时间，避免频繁查询
    }
    while (_g_player->pcm_task_handle && 
            eTaskGetState(_g_player->pcm_task_handle) != eDeleted) {
        vTaskDelay(pdMS_TO_TICKS(200)); // 延迟一段时间，避免频繁查
    }
#if 0
    if (_g_player->pcm_tcb) {
        free(_g_player->pcm_tcb);
    }
    if (_g_player->pcm_stack) {
        free(_g_player->pcm_stack);
    }
    if (_g_player->opus_stack) {
        free(_g_player->opus_stack);
    }
#endif
    if (_g_player->pcm_queue) {
        vQueueDeleteWithCaps(_g_player->pcm_queue);
    }
#if 0
    if (_g_player->opus_decodec_queue) {
        vQueueDeleteWithCaps(_g_player->opus_decodec_queue);
    }
#endif

    if (_g_player->wav_queue) {
        vQueueDeleteWithCaps(_g_player->wav_queue);
    }
    if (_g_player->player_event) {
        vEventGroupDelete(_g_player->player_event);
    }
    free(_g_player);
    _g_player = NULL;

}

joyinside_err_t joyinside_player_init()
{
    if (_g_player) {
        return JOYINSIDE_OK;
    }

    int ret = JOYINSIDE_OK;

    _g_player = malloc(sizeof(joyinside_player_handle_t));
    if (!_g_player) {
        joyinside_log_err("OOM at alloc player info.");
        return JOYINSIDE_ERR_NO_MEM;
    }
    memset(_g_player, 0x00, sizeof(joyinside_player_handle_t));
    _g_player->wav_player_state = JOYINSIDE_WAV_PLAYER_IDLE;
    _g_player->running = 1;

    _g_player->player_event = xEventGroupCreate();
    if (!_g_player->player_event) {
        joyinside_log_err("xEventGroupCreate player event failed.");
        ret = JOYINSIDE_ERR_FAIL;
        goto joyinside_player_init_error;
    }
    xEventGroupSetBits(_g_player->player_event, OPUS_OUT_EVENT_ID);

    _g_player->wav_queue = xQueueCreateWithCaps(2, sizeof(char *), MALLOC_CAP_SPIRAM);
    if (!_g_player->wav_queue ) {
        joyinside_log_err("Create opus queue error.");
        ret = JOYINSIDE_ERR_NO_MEM;
        goto joyinside_player_init_error;
    }

#if 0
    _g_player->opus_decodec_queue = xQueueCreateWithCaps(30, sizeof(struct opus_data *), MALLOC_CAP_SPIRAM);
    if (!_g_player->opus_decodec_queue ) {
        joyinside_log_err("Create opus queue error.");
        ret = JOYINSIDE_ERR_NO_MEM;
        goto joyinside_player_init_error;
    }
#endif
    _g_player->pcm_queue = xQueueCreateWithCaps(15, PLAY_FRAME_SIZE, MALLOC_CAP_SPIRAM);
    if (!_g_player->pcm_queue) {
        joyinside_log_err("Create opus queue error.");
        ret = JOYINSIDE_ERR_NO_MEM;
        goto joyinside_player_init_error;
    }

    _g_player->pcm_write_mutex = joyinside_mutex_create();
    if (!_g_player->pcm_write_mutex) {
        joyinside_log_err("Create pcm_write_mutex error.");
        ret = JOYINSIDE_ERR_NO_MEM;
        goto joyinside_player_init_error;
    }
    #if 0
    #define OPUS_STACK_SIZE (64*1024)
    _g_player->opus_stack = (StackType_t *)heap_caps_malloc(
                                    OPUS_STACK_SIZE * sizeof(StackType_t),
                                    MALLOC_CAP_SPIRAM);
    if (!_g_player->opus_stack) {
        joyinside_log_err("OOM at alloc opus task stack(%d).", OPUS_STACK_SIZE);
        ret = JOYINSIDE_ERR_NO_MEM;
        goto joyinside_player_init_error;
    }

    #define PCM_STACK_SIZE (8*1024)
    _g_player->pcm_stack = (StackType_t *)heap_caps_malloc(
                                    PCM_STACK_SIZE * sizeof(StackType_t),
                                    MALLOC_CAP_SPIRAM);
    if (!_g_player->pcm_stack) {
        joyinside_log_err("OOM at alloc pcm task stack(%d).", PCM_STACK_SIZE);
        ret = JOYINSIDE_ERR_NO_MEM;
        goto joyinside_player_init_error;
    }

    _g_player->pcm_tcb = (StaticTask_t *)malloc(sizeof(StaticTask_t)*2);
    if (!_g_player->pcm_tcb ) {
        joyinside_log_err("OOM at alloc pcm task tcb stack(%d).", PCM_STACK_SIZE);
        ret = JOYINSIDE_ERR_NO_MEM;
        goto joyinside_player_init_error;
    }

    _g_player->opus_tcb = _g_player->pcm_tcb + 1;
    #endif    
    /*
    _g_player->pcm_task_handle = xTaskCreateStaticPinnedToCore(joyinside_stream_out_task, "pcm_o", 
            PCM_STACK_SIZE, NULL, 12, _g_player->pcm_stack, _g_player->pcm_tcb, 1);
    */
    ret = xTaskCreatePinnedToCoreWithCaps(joyinside_stream_out_task, "pcm_o", 
            8 * 1024, NULL, 5, &_g_player->pcm_task_handle, 1, MALLOC_CAP_SPIRAM);
    if ( ret != pdPASS || _g_player->pcm_task_handle == NULL) {
        joyinside_log_err("Create stream out task error.");
        ret = JOYINSIDE_ERR_FAIL;
        goto joyinside_player_init_error;
    }

    //Must more 8K task
    #if 0
    _g_player->opus_task_handle = xTaskCreateStaticPinnedToCore(joyinside_stream_opus_decoder_task, "opus_d", 
            OPUS_STACK_SIZE, NULL, 9, _g_player->opus_stack, _g_player->opus_tcb, 1);
    #endif
    #if 0
    ret = xTaskCreatePinnedToCoreWithCaps(joyinside_stream_opus_decoder_task, "opus_d", 
            64 * 1024, NULL, 5, &_g_player->opus_task_handle, 1, MALLOC_CAP_SPIRAM);
    if ( ret != pdPASS || _g_player->opus_task_handle == NULL) {
        joyinside_log_err("Create opus decode task error.");
        ret = JOYINSIDE_ERR_FAIL;
        goto joyinside_player_init_error;
    }
    #endif
    #if 0
    ret = xTaskCreatePinnedToCore(joyinside_stream_play_wav_file_task, 
            "wav_p", 8 * 1024, (void*)_g_player, 11, &_g_player->wav_task_handle, 1);
    #endif
    ret = xTaskCreatePinnedToCoreWithCaps(joyinside_stream_play_wav_file_task, "wav_p", 
            8 * 1024, (void*)_g_player, 4, &_g_player->wav_task_handle, 1, MALLOC_CAP_INTERNAL);
    if ( ret != pdPASS || _g_player->wav_task_handle == NULL) {
        joyinside_log_err("xTaskCreatePinnedToCore Create play wav file task error.");
        ret = JOYINSIDE_ERR_FAIL;
        goto joyinside_player_init_error;
    }

    ret = JOYINSIDE_OK;

joyinside_player_init_error:

    if (ret != JOYINSIDE_OK) {
        joyinisde_player_deinit();
    }

    return ret;
}

joyinside_err_t joyinside_player_play_wav_file(char *file_name)
{
    if (!_g_player) {

    }
    if (_g_player->wav_player_state != JOYINSIDE_WAV_PLAYER_IDLE) {
        _g_player->wav_player_state = JOYINSIDE_WAV_PLAYER_STOP;
    }
  
    if (xQueueSend(_g_player->wav_queue, &file_name, pdMS_TO_TICKS(200)) == ESP_OK) {
        return JOYINSIDE_OK;
    }
    return JOYINSIDE_ERR_BUSY;
}

#if 0
int joyinside_player_play_opus(unsigned char *buf, int len)
{
    //joyinside_log_debug(">>>>>>>start player pcm.");
    if (!buf || len <= 0) {
        return JOYINSIDE_ERR_INVALID_ARG;
    }

    struct opus_data *opus = malloc(sizeof(struct opus_data) + len);
    if (!opus) {
        joyinside_log_err("OOM at alloc mem.");
        return JOYINSIDE_ERR_NO_MEM;
    }
    opus->data = ((uint8_t *)opus) + sizeof(struct opus_data);
    opus->len = len;
    memcpy(opus->data, buf, len);
    xQueueSend(_g_player->opus_decodec_queue, &opus, pdMS_TO_TICKS(200));
    if (_g_player->wav_player_state == JOYINSIDE_WAV_PLAYER_IDLE) {
        xEventGroupSetBits(_g_player->player_event, OPUS_OUT_EVENT_ID);
    }
    return JOYINSIDE_OK;
    
}
#endif

void joyinside_player_finish()
{
    if (!_g_player) {
        return;
    }
    _g_player->wav_player_state =  JOYINSIDE_WAV_PLAYER_STOP;
    _g_player->running = 0;
    
    return;
}


int joyinside_player_state() 
{
    return _g_player->wav_player_state;
}

int joyinside_player_stop() 
{
    //rb_reset(_g_player->pcm_data);
    return JOYINSIDE_OK;
}

int joyinside_player_pause()
{
    if (_g_player->wav_player_state == JOYINSIDE_WAV_PLAYER_PLAY ) {
        _g_player->wav_player_state = JOYINSIDE_WAV_PLAYER_PAUSE;
        return JOYINSIDE_OK;
    }
    return JOYINSIDE_ERR_FAIL;
    
}

int joyinside_player_conitnue()
{
    if (_g_player->wav_player_state ==  JOYINSIDE_WAV_PLAYER_PAUSE) {
        _g_player->wav_player_state = JOYINSIDE_WAV_PLAYER_PLAY;
        return JOYINSIDE_OK;
    }
    return JOYINSIDE_ERR_FAIL;
}

void joyinside_player_pcm_reset()
{
    if (!_g_player) {
        return;
    }
    xEventGroupClearBits(_g_player->player_event, PCM_OUT_EVENT_ID);
    int16_t* buffer = malloc(PLAY_FRAME_SIZE * sizeof(unsigned char));
    if (!buffer) {
        joyinside_log_err("OOM at alloc strem out task.");
        vTaskDelete(NULL);
        return;
    }
    int drop = uxQueueMessagesWaiting(_g_player->pcm_queue);
    while ( drop-- > 0) {
        xQueueReceive(_g_player->pcm_queue, buffer, pdMS_TO_TICKS(200));
    }
    free(buffer);
    //xEventGroupSetBits(_g_player->player_event, PCM_OUT_EVENT_ID);
    return;
}

#if 0
void joyinside_player_opus_reset()
{
    if (!_g_player) {
        return;
    }
    xEventGroupClearBits(_g_player->player_event, OPUS_OUT_EVENT_ID);
    char *opus = NULL;
    //int drop = uxQueueMessagesWaiting(_g_player->opus_decodec_queue);
    //while ( drop-- > 0) {
        //if (xQueueReceive(_g_player->opus_decodec_queue, &opus, pdMS_TO_TICKS(200)) == pdPASS) {
    
        while(xQueueReceive(_g_player->opus_decodec_queue, &opus, 0) == pdPASS) {
            if (opus) {
                free(opus); opus = NULL;
            }
        }
        
    //}
    return;
}
#endif

void joyinside_player_audio_reset()
{
    joyinside_player_opus_reset();
    joyinside_player_pcm_reset();
}