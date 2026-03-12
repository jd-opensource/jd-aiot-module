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
    QueueHandle_t opus_queue;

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
#define OPUS_IN_EVENT_ID (0x01 << 2)

static joyinside_player_handle_t *_global_player = NULL;

static void joyinside_stream_out_task(void *arg)
{
    int16_t* buffer = malloc(PLAY_FRAME_SIZE * sizeof(unsigned char));
    if (!buffer) {
        joyinside_log_err("OOM at alloc strem out task.");
        vTaskDelete(NULL);
        return;
    }
    int play = 0;
    while(_global_player->running) {

        xEventGroupWaitBits(_global_player->player_event, 
                PCM_OUT_EVENT_ID, pdFALSE, pdFALSE, portMAX_DELAY);
        if (!_global_player->running) {
            break;
        }

        if ((uxQueueMessagesWaiting(_global_player->pcm_queue) >= 5)) {
            while (uxQueueMessagesWaiting(_global_player->pcm_queue) > 0) {
                EventBits_t bits = xEventGroupGetBits(_global_player->player_event);
                if (!(bits & PCM_OUT_EVENT_ID) || !_global_player->running ) {
                    break;
                }
                memset(buffer, 0x00, PLAY_FRAME_SIZE);
                xQueueReceive(_global_player->pcm_queue, buffer, 0);
                board_output_data(buffer, PLAY_FRAME_SIZE);
                play = 0;
            }
        } else {
            xEventGroupClearBits(_global_player->player_event, PCM_OUT_EVENT_ID);
        }
    }
    vTaskDelete(NULL);
    return;
}

struct opus_data {
    int len;
    int index;
    uint8_t *data;
};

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
    int ret = 0;
    struct opus_header header = {0x00};
    int index = 0, read_head = 0;
    uint8_t *opus = NULL;
    while(_global_player->running) {
        xEventGroupWaitBits(_global_player->player_event, 
                OPUS_OUT_EVENT_ID, pdFALSE, pdFALSE, portMAX_DELAY);
        if (!_global_player->running) {
            break;
        }
        if (xQueueReceive(_global_player->opus_queue, &opus_data, pdMS_TO_TICKS(2000)) == pdPASS) {
            memset(buffer, 0x00, PLAY_FRAME_SIZE);
            ret = opus_decode(decoder, opus_data->data, opus_data->len, buffer, PLAY_FRAME_SIZE, 0);
            if (ret > 0) {
                xQueueSend(_global_player->pcm_queue, buffer, pdMS_TO_TICKS(2000));
                xEventGroupSetBits(_global_player->player_event, PCM_OUT_EVENT_ID);
            }
            free(opus_data);
            opus_data = NULL;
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
    joyinside_log_debug("_global_player->running in wav is %d", _global_player->running);
    while(_global_player->running) {
        
        if (xQueueReceive(_global_player->wav_queue, &filename, portMAX_DELAY) == pdPASS) {
            
            wav_decoder = wav_decoder_open(filename);
            if (wav_decoder == NULL) {
               joyinside_log_err("wav file(%s) open failed.\n", filename);
               continue;
            }
            
            channels = wav_decoder_get_channel(wav_decoder);
            sample_rate = wav_decoder_get_sample_rate(wav_decoder);
            joyinside_log_debug("start to play %s, channels:%d, sample rate:%d \n", filename, channels, sample_rate );
            
            _global_player->wav_player_state = JOYINSIDE_WAV_PLAYER_PLAY;
            joyinside_player_audio_reset();
            xEventGroupClearBits(_global_player->player_event, OPUS_OUT_EVENT_ID);
            while (wav_decoder != NULL) {
                switch (_global_player->wav_player_state) {
                case JOYINSIDE_WAV_PLAYER_PLAY:
                case JOYINSIDE_WAV_PLAYER_CONTINUE:
                {
                    size = wav_decoder_run(wav_decoder, buffer, PLAY_FRAME_SIZE);
                    if (size < PLAY_FRAME_SIZE) {
                        memset(buffer + size, 0, PLAY_FRAME_SIZE - size);
                        wav_decoder_close(wav_decoder);
                        wav_decoder = NULL;
                    }
                    xQueueSend(_global_player->pcm_queue, buffer, pdMS_TO_TICKS(2000));
                    xEventGroupSetBits(_global_player->player_event, PCM_OUT_EVENT_ID);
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
            xEventGroupSetBits(_global_player->player_event, OPUS_OUT_EVENT_ID);
            _global_player->wav_player_state = JOYINSIDE_WAV_PLAYER_IDLE;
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
    if (!_global_player) {
        return;
    }
    _global_player->running = 0;

    if (_global_player->player_event) {
        xEventGroupSetBits(_global_player->player_event, OPUS_OUT_EVENT_ID);
        xEventGroupSetBits(_global_player->player_event, WAV_OUT_EVENT_ID);
        xEventGroupSetBits(_global_player->player_event, PCM_OUT_EVENT_ID);
    }

    while (_global_player->opus_task_handle && 
            eTaskGetState(_global_player->opus_task_handle) != eDeleted) {
        vTaskDelay(pdMS_TO_TICKS(200)); // 延迟一段时间，避免频繁查询
    }
    while (_global_player->wav_task_handle && 
            eTaskGetState(_global_player->wav_task_handle) != eDeleted) {
        vTaskDelay(pdMS_TO_TICKS(200)); // 延迟一段时间，避免频繁查询
    }
    while (_global_player->pcm_task_handle && 
            eTaskGetState(_global_player->pcm_task_handle) != eDeleted) {
        vTaskDelay(pdMS_TO_TICKS(200)); // 延迟一段时间，避免频繁查
    }
#if 0
    if (_global_player->pcm_tcb) {
        free(_global_player->pcm_tcb);
    }
    if (_global_player->pcm_stack) {
        free(_global_player->pcm_stack);
    }
    if (_global_player->opus_stack) {
        free(_global_player->opus_stack);
    }
#endif
    if (_global_player->pcm_queue) {
        vQueueDeleteWithCaps(_global_player->pcm_queue);
    }
    if (_global_player->opus_queue) {
        vQueueDeleteWithCaps(_global_player->opus_queue);
    }
    if (_global_player->wav_queue) {
        vQueueDeleteWithCaps(_global_player->wav_queue);
    }
    if (_global_player->player_event) {
        vEventGroupDelete(_global_player->player_event);
    }
    free(_global_player);
    _global_player = NULL;

}

joyinside_err_t joyinside_player_init()
{
    if (_global_player) {
        return JOYINSIDE_OK;
    }

    int ret = JOYINSIDE_OK;

    _global_player = malloc(sizeof(joyinside_player_handle_t));
    if (!_global_player) {
        joyinside_log_err("OOM at alloc player info.");
        return JOYINSIDE_ERR_NO_MEM;
    }
    memset(_global_player, 0x00, sizeof(joyinside_player_handle_t));
    _global_player->wav_player_state = JOYINSIDE_WAV_PLAYER_IDLE;
    _global_player->running = 1;

    _global_player->player_event = xEventGroupCreate();
    if (!_global_player->player_event) {
        joyinside_log_err("xEventGroupCreate player event failed.");
        ret = JOYINSIDE_ERR_FAIL;
        goto joyinside_player_init_error;
    }
    xEventGroupSetBits(_global_player->player_event, OPUS_OUT_EVENT_ID);

    _global_player->wav_queue = xQueueCreateWithCaps(2, sizeof(char *), MALLOC_CAP_SPIRAM);
    if (!_global_player->wav_queue ) {
        joyinside_log_err("Create opus queue error.");
        ret = JOYINSIDE_ERR_NO_MEM;
        goto joyinside_player_init_error;
    }

    _global_player->opus_queue = xQueueCreateWithCaps(30, sizeof(struct opus_data *), MALLOC_CAP_SPIRAM);
    if (!_global_player->opus_queue ) {
        joyinside_log_err("Create opus queue error.");
        ret = JOYINSIDE_ERR_NO_MEM;
        goto joyinside_player_init_error;
    }

    _global_player->pcm_queue = xQueueCreateWithCaps(5, PLAY_FRAME_SIZE, MALLOC_CAP_SPIRAM);
    if (!_global_player->pcm_queue) {
        joyinside_log_err("Create opus queue error.");
        ret = JOYINSIDE_ERR_NO_MEM;
        goto joyinside_player_init_error;
    }

    _global_player->pcm_write_mutex = joyinside_mutex_create();
    if (!_global_player->pcm_write_mutex) {
        joyinside_log_err("Create pcm_write_mutex error.");
        ret = JOYINSIDE_ERR_NO_MEM;
        goto joyinside_player_init_error;
    }
    #if 0
    #define OPUS_STACK_SIZE (64*1024)
    _global_player->opus_stack = (StackType_t *)heap_caps_malloc(
                                    OPUS_STACK_SIZE * sizeof(StackType_t),
                                    MALLOC_CAP_SPIRAM);
    if (!_global_player->opus_stack) {
        joyinside_log_err("OOM at alloc opus task stack(%d).", OPUS_STACK_SIZE);
        ret = JOYINSIDE_ERR_NO_MEM;
        goto joyinside_player_init_error;
    }

    #define PCM_STACK_SIZE (8*1024)
    _global_player->pcm_stack = (StackType_t *)heap_caps_malloc(
                                    PCM_STACK_SIZE * sizeof(StackType_t),
                                    MALLOC_CAP_SPIRAM);
    if (!_global_player->pcm_stack) {
        joyinside_log_err("OOM at alloc pcm task stack(%d).", PCM_STACK_SIZE);
        ret = JOYINSIDE_ERR_NO_MEM;
        goto joyinside_player_init_error;
    }

    _global_player->pcm_tcb = (StaticTask_t *)malloc(sizeof(StaticTask_t)*2);
    if (!_global_player->pcm_tcb ) {
        joyinside_log_err("OOM at alloc pcm task tcb stack(%d).", PCM_STACK_SIZE);
        ret = JOYINSIDE_ERR_NO_MEM;
        goto joyinside_player_init_error;
    }

    _global_player->opus_tcb = _global_player->pcm_tcb + 1;
    #endif    
    /*
    _global_player->pcm_task_handle = xTaskCreateStaticPinnedToCore(joyinside_stream_out_task, "pcm_o", 
            PCM_STACK_SIZE, NULL, 12, _global_player->pcm_stack, _global_player->pcm_tcb, 1);
    */
    ret = xTaskCreatePinnedToCoreWithCaps(joyinside_stream_out_task, "pcm_o", 
            8 * 1024, NULL, 12, &_global_player->pcm_task_handle, 1, MALLOC_CAP_SPIRAM);
    if ( ret != pdPASS || _global_player->pcm_task_handle == NULL) {
        joyinside_log_err("Create stream out task error.");
        ret = JOYINSIDE_ERR_FAIL;
        goto joyinside_player_init_error;
    }

    //Must more 8K task
    #if 0
    _global_player->opus_task_handle = xTaskCreateStaticPinnedToCore(joyinside_stream_opus_decoder_task, "opus_d", 
            OPUS_STACK_SIZE, NULL, 9, _global_player->opus_stack, _global_player->opus_tcb, 1);
    #endif
    ret = xTaskCreatePinnedToCoreWithCaps(joyinside_stream_opus_decoder_task, "opus_d", 
            64 * 1024, NULL, 8, &_global_player->opus_task_handle, 1, MALLOC_CAP_SPIRAM);
    if ( ret != pdPASS || _global_player->opus_task_handle == NULL) {
        joyinside_log_err("Create opus decode task error.");
        ret = JOYINSIDE_ERR_FAIL;
        goto joyinside_player_init_error;
    }
    #if 0
    ret = xTaskCreatePinnedToCore(joyinside_stream_play_wav_file_task, 
            "wav_p", 8 * 1024, (void*)_global_player, 11, &_global_player->wav_task_handle, 1);
    #endif
    ret = xTaskCreatePinnedToCoreWithCaps(joyinside_stream_play_wav_file_task, "wav_p", 
            8 * 1024, (void*)_global_player, 11, &_global_player->wav_task_handle, 1, MALLOC_CAP_INTERNAL);
    if ( ret != pdPASS || _global_player->wav_task_handle == NULL) {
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
    if (!_global_player) {

    }
    if (_global_player->wav_player_state != JOYINSIDE_WAV_PLAYER_IDLE) {
        _global_player->wav_player_state = JOYINSIDE_WAV_PLAYER_STOP;
    }
  
    if (xQueueSend(_global_player->wav_queue, &file_name, pdMS_TO_TICKS(200)) == ESP_OK) {
        return JOYINSIDE_OK;
    }
    return JOYINSIDE_ERR_BUSY;
}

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
    xQueueSend(_global_player->opus_queue, &opus, pdMS_TO_TICKS(200));
    if (_global_player->wav_player_state == JOYINSIDE_WAV_PLAYER_IDLE) {
        xEventGroupSetBits(_global_player->player_event, OPUS_OUT_EVENT_ID);
    }
    return JOYINSIDE_OK;
    
}

void joyinside_player_finish()
{
    if (!_global_player) {
        return;
    }
    _global_player->wav_player_state =  JOYINSIDE_WAV_PLAYER_STOP;
    _global_player->running = 0;
    
    return;
}


int joyinside_player_state() 
{
    return _global_player->wav_player_state;
}

int joyinside_player_stop() 
{
    //rb_reset(_global_player->pcm_data);
    return JOYINSIDE_OK;
}

int joyinside_player_pause()
{
    if (_global_player->wav_player_state == JOYINSIDE_WAV_PLAYER_PLAY ) {
        _global_player->wav_player_state = JOYINSIDE_WAV_PLAYER_PAUSE;
        return JOYINSIDE_OK;
    }
    return JOYINSIDE_ERR_FAIL;
    
}

int joyinside_player_conitnue()
{
    if (_global_player->wav_player_state ==  JOYINSIDE_WAV_PLAYER_PAUSE) {
        _global_player->wav_player_state = JOYINSIDE_WAV_PLAYER_PLAY;
        return JOYINSIDE_OK;
    }
    return JOYINSIDE_ERR_FAIL;
}

void joyinside_player_pcm_reset()
{
    if (!_global_player) {
        return;
    }
    xEventGroupClearBits(_global_player->player_event, PCM_OUT_EVENT_ID);
    int16_t* buffer = malloc(PLAY_FRAME_SIZE * sizeof(unsigned char));
    if (!buffer) {
        joyinside_log_err("OOM at alloc strem out task.");
        vTaskDelete(NULL);
        return;
    }
    int drop = uxQueueMessagesWaiting(_global_player->pcm_queue);
    while ( drop-- > 0) {
        xQueueReceive(_global_player->pcm_queue, buffer, pdMS_TO_TICKS(200));
    }
    free(buffer);
    //xEventGroupSetBits(_global_player->player_event, PCM_OUT_EVENT_ID);
    return;
}

void joyinside_player_opus_reset()
{
    if (!_global_player) {
        return;
    }
    xEventGroupClearBits(_global_player->player_event, OPUS_OUT_EVENT_ID);
    char *opus = NULL;
    //int drop = uxQueueMessagesWaiting(_global_player->opus_queue);
    //while ( drop-- > 0) {
        //if (xQueueReceive(_global_player->opus_queue, &opus, pdMS_TO_TICKS(200)) == pdPASS) {
    
        while(xQueueReceive(_global_player->opus_queue, &opus, 0) == pdPASS) {
            if (opus) {
                free(opus); opus = NULL;
            }
        }
        
    //}
    return;
}

void joyinside_player_audio_reset()
{
    joyinside_player_opus_reset();
    joyinside_player_pcm_reset();
}