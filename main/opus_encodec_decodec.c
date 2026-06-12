
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
//#include "wav_decoder.h"
#include "freertos/queue.h"
#include "freertos/idf_additions.h"
#include "esp_heap_caps.h"

#include "opus.h"

#include "audio.h"

#include "joyinside_err.h"
#include "joyinside_log.h"

#include "ringbuf.h"

#include "opus_encodec_decodec.h"

//#include "joyinside_player.h"

#define DECODEC_RATE 16000
#define DECODEC_CHANNEL 1
#define DECODEC_BIT 16
#define DECODEC_FRAME_SIZE_MS 60
#define DECODEC_FRAME_SIZE (DECODEC_RATE * DECODEC_FRAME_SIZE_MS / 1000 * (DECODEC_BIT/8))
#define DECODEC_FRAME_SEC_COUNT(s)    ((s)*1000/DECODEC_FRAME_SIZE_MS)

#define ENCODEC_RATE 16000
#define ENCODE_CHANNEL 1
#define ENCODEC_BIT 16
#define ENCODEC_FRAME_SIZE_MS 60
#define ENCODEC_FRAME_SIZE (DECODEC_RATE * DECODEC_FRAME_SIZE_MS / 1000 * (DECODEC_BIT/8))
#define ENCODEC_FRAME_SEC_COUNT(s)    ((s)*1000/ENCODEC_FRAME_SIZE_MS)


struct opus_t {
    QueueHandle_t opus_decodec_queue;
    QueueHandle_t opus_out_queue;

    EventGroupHandle_t event;
    TaskHandle_t opus_task_handle;

    SemaphoreHandle_t decode_mutex;

    ringbuf_handle_t encodec_pcm_rb;

    bool running;

    OpusDecoder *decoder;
    OpusEncoder *encoder;
};

struct opus_t *_g_opus = NULL;

#define OPUS_FRAME_MAX (512)
#define buff_MAX (4*1024)

#define OPUS_DECODEC_EVENT_ID (0x01 << 0)
#define OPUS_ENCODEC_EVENT_ID (0x01 << 1)

extern void joyinside_cloud_audio_send_start();

static void opus_task(void *arg)
{
    int ret = 0;    
    int16_t* buff = NULL;
    uint8_t *opus = NULL;   

    _g_opus->decoder = opus_decoder_create(DECODEC_RATE, DECODEC_CHANNEL, &ret);
    if (!_g_opus->decoder || ret != OPUS_OK) {
        joyinside_log_err("opus create decoder error: %d.\n", ret);
        goto opus_task_end;
    }
    opus_decoder_ctl(_g_opus->decoder, OPUS_SET_LSB_DEPTH(16));
    opus_decoder_ctl(_g_opus->decoder, OPUS_SET_EXPERT_FRAME_DURATION(OPUS_FRAMESIZE_60_MS));

    _g_opus->encoder = opus_encoder_create(ENCODEC_RATE, ENCODE_CHANNEL, OPUS_APPLICATION_VOIP, &ret);
    if (!_g_opus->encoder || ret != OPUS_OK) {
        joyinside_log_err("Create opus encoder error: %d", ret);
        goto opus_task_end;
    }
    opus_encoder_ctl(_g_opus->encoder, OPUS_SET_COMPLEXITY(3)); // 设置编码复杂度（0-10，默认10），适当降低
    opus_encoder_ctl(_g_opus->encoder, OPUS_SET_DTX(1)); // 启用非连续传输（DTX），静音时产生极少量数据
    opus_encoder_ctl(_g_opus->encoder, OPUS_SET_BITRATE(ENCODEC_RATE));
    opus_encoder_ctl(_g_opus->encoder, OPUS_SET_EXPERT_FRAME_DURATION(OPUS_FRAMESIZE_60_MS));

    buff = heap_caps_malloc(buff_MAX, MALLOC_CAP_SPIRAM);
    if (!buff) {
        joyinside_log_err("OOM at alloc stream out buff.");
        goto opus_task_end;
    }

    opus = heap_caps_malloc(OPUS_FRAME_MAX, MALLOC_CAP_SPIRAM);
    if (!opus) {
        joyinside_log_err("OOM at alloc opus buff.");
        goto opus_task_end;
    }
    joyinside_log_info(">>opus task start.");
    while(_g_opus->running) {
        EventBits_t bits = xEventGroupWaitBits(_g_opus->event, 
                OPUS_DECODEC_EVENT_ID | OPUS_ENCODEC_EVENT_ID, pdFALSE, pdFALSE, portMAX_DELAY);
        if (!_g_opus->running) {
            break;
        }

        //joyinside_log_debug(">>opus task running.");

        if (bits & OPUS_DECODEC_EVENT_ID) {
            memset(opus, 0x00, OPUS_FRAME_MAX);
            ret = uxQueueMessagesWaiting(_g_opus->opus_decodec_queue);
            if ( ret > 0) {
                //joyinside_log_debug("> opus decodec queue count: %d", ret);
                if (xQueueReceive(_g_opus->opus_decodec_queue, opus, 0) == pdPASS) {
                    memset(buff, 0x00, DECODEC_FRAME_SIZE);
                    int opus_len = *(int *)opus;
                    //joyinside_log_debug("decode_mutex ....: %d", opus_len);
                    if (_g_opus->decode_mutex && xSemaphoreTake(_g_opus->decode_mutex, portMAX_DELAY) == pdTRUE) {             
                        if (opus_decode(_g_opus->decoder, opus+sizeof(int), opus_len, buff, DECODEC_FRAME_SIZE, 0) > 0) {
                            app_audio_play((uint8_t *)buff, DECODEC_FRAME_SIZE);
                            #if 0
                            xQueueSend(_global_player->pcm_out_queue, buff, pdMS_TO_TICKS(200));
                            xEventGroupSetBits(_global_player->player_event, PCM_OUT_EVENT_ID);
                            #endif
                        }
                        xSemaphoreGive(_g_opus->decode_mutex);
                    }
                    //joyinside_log_debug("opus_decoder_len end: %d", opus_len);
                }
            } else {
                xEventGroupClearBits(_g_opus->event, OPUS_DECODEC_EVENT_ID);
            }
        }

        if (bits & OPUS_ENCODEC_EVENT_ID) {
            ret = rb_bytes_filled(_g_opus->encodec_pcm_rb);
            //joyinside_log_debug("opus need encode pcm size: %d", ret);
            if (ret >= ENCODEC_FRAME_SIZE) {
                memset(buff, 0x00, ENCODEC_FRAME_SIZE);
                int pcm_len = rb_read(_g_opus->encodec_pcm_rb, (char *)buff, ENCODEC_FRAME_SIZE, 0);
                if (pcm_len > 0) {
                    memset(opus, 0x00, OPUS_FRAME_MAX);
                    int olen = opus_encode(_g_opus->encoder, buff, ENCODEC_FRAME_SIZE, opus+sizeof(int), OPUS_FRAME_MAX);
                    if (olen > 0) {
                        *(int *)opus = olen;
                        ret = xQueueSend(_g_opus->opus_out_queue, opus, 0); //pdMS_TO_TICKS(20));
                        if (ret != pdPASS) {
                            joyinside_log_err("xQueueSend opus_out_queue error: %d, queue count = %d.",
                                ret, uxQueueMessagesWaiting(_g_opus->opus_out_queue));
                        }
                        joyinside_cloud_audio_send_start();
                        //joyinside_log_debug(">>>>>>>>>>>>>>>111>>>>>>>>>>>>>");
                    } else {
                        joyinside_log_debug(">>>>>>>>>>>>>>>>>>>>>>>>>>>>");
                    }
                }
            } else {
                xEventGroupClearBits(_g_opus->event, OPUS_ENCODEC_EVENT_ID);
            }
        }
    }

opus_task_end:

    if (_g_opus->decoder) {
        opus_decoder_destroy(_g_opus->decoder);
        _g_opus->decoder = NULL;
    }

    if (_g_opus->encoder) {
        opus_encoder_destroy(_g_opus->encoder);
        _g_opus->encoder = NULL;
    }

    if (buff) {
        free(buff);
    }

    if (opus) {
        free(opus);
    }
    joyinside_log_err(">>opus task stop.");

    vTaskDelete(NULL);
}

QueueHandle_t opus_get_encodec_queue()
{
    return _g_opus?_g_opus->opus_out_queue:NULL;
}

void opus_encodec_queue_reset()
{
    if (!_g_opus || !_g_opus->opus_out_queue) {
        return;
    }
    uint8_t *opus = heap_caps_malloc(OPUS_FRAME_MAX, MALLOC_CAP_SPIRAM);
    while (xQueueReceive(_g_opus->opus_out_queue, opus, 0) == pdPASS) {
        //Donothing, drop the frames.
    }
    heap_caps_free(opus);
    return;
}


int opus_decodec_frame(uint8_t *data, int len)
{
    if (len > OPUS_FRAME_MAX-sizeof(int)) {
        joyinside_log_err("The frame is too large. The large limit: %d, but the opus frame is: %d", OPUS_FRAME_MAX, len);
        return JOYINSIDE_ERR_FAIL;
    }
    uint8_t *opus = heap_caps_malloc(OPUS_FRAME_MAX, MALLOC_CAP_SPIRAM);
    if (!opus) {
        joyinside_log_err("OOM at alloc opus data int decdec send, drop this frame.");
        return JOYINSIDE_ERR_NO_MEM;
    }
    memset(opus, 0x00, OPUS_FRAME_MAX);
    *(int *)opus = len;
    memcpy(opus + sizeof(int), data, len);
    if (xQueueSend(_g_opus->opus_decodec_queue, opus, pdMS_TO_TICKS(1000)) != pdPASS) {
        joyinside_log_warn("Can't send the opus to the decodec queue, drop it.");
    }
    opus_decode_start();
    free(opus);
    return JOYINSIDE_OK;
}

void opus_decodec_reset()
{
    if (!_g_opus || !_g_opus->opus_decodec_queue) {
        return;
    }
    uint8_t *opus = heap_caps_malloc(OPUS_FRAME_MAX, MALLOC_CAP_SPIRAM);
    if (!opus) {
        joyinside_log_err("OOM at alloc opus data int decdec send, drop this frame.");
        return;
    }
    xEventGroupClearBits(_g_opus->event, OPUS_DECODEC_EVENT_ID);
    while (xQueueReceive(_g_opus->opus_decodec_queue, opus, 0) == pdPASS) {
        //Donothing, drop the frames.
    }
    heap_caps_free(opus);
    //joyinside_log_debug(">>>>>>>wait reset");
    if (_g_opus->decode_mutex && (xSemaphoreTake(_g_opus->decode_mutex, portMAX_DELAY) == pdTRUE)) { 
        if (_g_opus->decoder) {
            opus_decoder_ctl(_g_opus->decoder, OPUS_RESET_STATE);
        }
        xSemaphoreGive(_g_opus->decode_mutex);
        joyinside_log_debug(">>>>>>>wait release.");
    }
    //joyinside_log_debug(">>>>>>>wait reset end");
    return;
}

int opus_encode_pcm(uint8_t *pcm, int len)
{
    //joyinside_log_debug(">>>>>>>>>>>>>>>>>>>>>>22222.");
    if (!_g_opus || !_g_opus->encodec_pcm_rb || len > ENCODEC_FRAME_SIZE) {
        joyinside_log_warn(">>>>>>>>>>>>>>>>>>>>>>encode pcm error.");
        return JOYINSIDE_ERR_FAIL;
    }
    if (rb_bytes_available(_g_opus->encodec_pcm_rb) >= len) {
        rb_write(_g_opus->encodec_pcm_rb, (char *)pcm, len, pdMS_TO_TICKS(300));
    }

    //if (rb_bytes_available(_g_opus->encodec_pcm_rb) <= rb_bytes_filled(_g_opus->encodec_pcm_rb)) {
        opus_encode_start();
    //}

    return JOYINSIDE_OK;
}

int opus_encode_pcm_reset()
{
    if (_g_opus && _g_opus->encodec_pcm_rb) {
        rb_reset(_g_opus->encodec_pcm_rb);
        return JOYINSIDE_OK;
    }
    return JOYINSIDE_ERR_FAIL;
}

void opus_deinit()
{
    if (!_g_opus) {
        return;
    }

    _g_opus->running = false;

    xEventGroupSetBits(_g_opus->event, OPUS_DECODEC_EVENT_ID);
    xEventGroupSetBits(_g_opus->event, OPUS_ENCODEC_EVENT_ID);
    
    if (_g_opus->decode_mutex) {
        xSemaphoreGive(_g_opus->decode_mutex);
        vSemaphoreDelete(_g_opus->decode_mutex);
    }

    while (_g_opus->opus_task_handle && 
            eTaskGetState(_g_opus->opus_task_handle) != eDeleted) {
        vTaskDelay(pdMS_TO_TICKS(200)); // 延迟一段时间，避免频繁查询
    }

    rb_destroy(_g_opus->encodec_pcm_rb);

    free(_g_opus);
    _g_opus = NULL;
}

int opus_init()
{
    if ( _g_opus ) {
        return JOYINSIDE_ERR_BUSY;
    }
    int ret = JOYINSIDE_OK;

    _g_opus = malloc(sizeof(struct opus_t));
    if (!_g_opus) {
        joyinside_log_err("OOM at alloc struct opus data.");
        return JOYINSIDE_ERR_NO_MEM;
    }
    memset(_g_opus, 0x00, sizeof(struct opus_t));

    _g_opus->decode_mutex = xSemaphoreCreateBinary();
    if (!_g_opus->decode_mutex) {
        joyinside_log_err("create decode_mutex semaphore failed");
        return ESP_ERR_NO_MEM;
    }
    xSemaphoreGive(_g_opus->decode_mutex);

    _g_opus->opus_out_queue = 
            xQueueCreateWithCaps(ENCODEC_FRAME_SEC_COUNT(10),
                                 OPUS_FRAME_MAX, MALLOC_CAP_SPIRAM);
    if (!_g_opus->opus_out_queue) {
        joyinside_log_err("Create queue error.\n");
        ret = JOYINSIDE_ERR_NO_MEM;
        goto opus_init_end;
    }

    _g_opus->opus_decodec_queue = 
            xQueueCreateWithCaps(DECODEC_FRAME_SEC_COUNT(3),
                                 OPUS_FRAME_MAX, MALLOC_CAP_SPIRAM);
    if (!_g_opus->opus_decodec_queue) {
        joyinside_log_err("Create opus decode queue error.\n");
        ret = JOYINSIDE_ERR_NO_MEM;
        goto opus_init_end;
    }

    _g_opus->event = xEventGroupCreate();
    if (!_g_opus->event) {
        joyinside_log_err("xEventGroupCreate opus event failed.");
        ret = JOYINSIDE_ERR_FAIL;
        goto opus_init_end;
    }

    _g_opus->encodec_pcm_rb = rb_create(ENCODEC_FRAME_SIZE, ENCODEC_FRAME_SEC_COUNT(3));
    if (!_g_opus->encodec_pcm_rb) {
        joyinside_log_err(">>Create auido ringbuf error.\n");
        ret = JOYINSIDE_ERR_NO_MEM;
        goto opus_init_end;
    }

    _g_opus->running = 1;

    ret = xTaskCreatePinnedToCoreWithCaps(opus_task, "opus", 
            128 * 1024, NULL, 12, &_g_opus->opus_task_handle, 0, MALLOC_CAP_SPIRAM);
    if ( ret != pdPASS || _g_opus->opus_task_handle == NULL) {
        joyinside_log_err("Create opus decode task error.");
        ret = JOYINSIDE_ERR_FAIL;
        goto opus_init_end;
    }

    ret = JOYINSIDE_OK;

opus_init_end:

    if (ret != JOYINSIDE_OK) {
        opus_deinit();
    }

    return ret;

}

int opus_encode_start()
{
    if (!_g_opus || !_g_opus->event) {
        return JOYINSIDE_ERR_FAIL;
    }
    xEventGroupSetBits(_g_opus->event, OPUS_ENCODEC_EVENT_ID);
    return JOYINSIDE_OK;
}

int opus_encode_stop()
{
    if (!_g_opus || !_g_opus->event) {
        joyinside_log_err("opus encode stop error.");
        return JOYINSIDE_ERR_FAIL;
    }
    //xEventGroupClearBits(_g_opus->event, OPUS_ENCODEC_EVENT_ID);
    return JOYINSIDE_OK;
}

int opus_decode_start()
{
    xEventGroupSetBits(_g_opus->event, OPUS_DECODEC_EVENT_ID);
    return JOYINSIDE_OK;
}

int opus_decode_stop()
{
    xEventGroupClearBits(_g_opus->event, OPUS_DECODEC_EVENT_ID);
    return JOYINSIDE_OK;
}
