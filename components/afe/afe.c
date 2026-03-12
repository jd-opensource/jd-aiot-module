/*
   This example code is in the Public Domain (or CC0 licensed, at your option.)

   Unless required by applicable law or agreed to in writing, this
   software is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR
   CONDITIONS OF ANY KIND, either express or implied.
*/
#include <stdio.h>
#include <stdlib.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
//#include <freertos/event_groups.h>
#include "freertos/queue.h"

#include "esp_wn_iface.h"
#include "esp_wn_models.h"
#include "esp_afe_sr_models.h"

#include "esp_mn_iface.h"
#include "esp_mn_models.h"
#include "model_path.h"
#include "string.h"
#include "ringbuf.h"

#include "board.h"
//#include "esp_board_init.h"

#include "joyinside_log.h"

//#include "state.h"
#include "joyinside_event.h"
#include "afe.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"

typedef struct {
    esp_afe_sr_iface_t *w_afe_iface;
    esp_afe_sr_data_t *w_afe_data;

    esp_afe_sr_iface_t *v_afe_iface;
    esp_afe_sr_data_t *v_afe_data;

    ringbuf_handle_t rb;
    afe_status_cb_t status_cb;
    void *user_ptr;

    uint16_t silence_times;
    uint16_t talk;              //正在对话中
    uint8_t running:1;          //整体运行
    uint8_t enable:1;
    uint8_t revert:6;

    EventGroupHandle_t afe_event;

} afe_data_t;

#define AFE_EVENT_ENABLE_BIT    (1 << 0)
#define AFE_EVENT_WAKEUP_BIT    (1 << 1)
#define AFE_EVENT_VOICE_BIT     (1 << 2)
#define AFE_EVENT_SEND_BIT      (1 << 3)

static afe_data_t *_g_afe_handle = NULL;

int get_talk_status()
{
    return _g_afe_handle?_g_afe_handle->talk:0;
}

void set_talk_status(uint16_t talk)
{
    joyinside_log_info(">>>>>>>>set talk status: %d", talk);
    if ( !_g_afe_handle ) {
        return;
    }
    _g_afe_handle->talk = talk;
    if (_g_afe_handle->enable == 0) {
        //Just record the talk status
        return;
    }
    if (talk) {
        xEventGroupClearBits(_g_afe_handle->afe_event, AFE_EVENT_WAKEUP_BIT);
        xEventGroupSetBits(_g_afe_handle->afe_event, AFE_EVENT_VOICE_BIT);
    } else {
        //talk is false, need to check
        xEventGroupSetBits(_g_afe_handle->afe_event, AFE_EVENT_WAKEUP_BIT);
        //talk stop
        xEventGroupClearBits(_g_afe_handle->afe_event, AFE_EVENT_VOICE_BIT);

        afe_audio_reset();
    }
}

void afe_enable(bool enable)
{
    if (!_g_afe_handle) {
        return;
    }
    joyinside_log_debug(">>>>>afe enable %s.", enable?"true":"false");
    _g_afe_handle->enable = enable?1:0;
    if (enable) {
        if (_g_afe_handle->talk) {
            xEventGroupClearBits(_g_afe_handle->afe_event, AFE_EVENT_WAKEUP_BIT);
            xEventGroupSetBits(_g_afe_handle->afe_event, AFE_EVENT_VOICE_BIT);
        } else {
            //talk is false, need to check
            xEventGroupSetBits(_g_afe_handle->afe_event, AFE_EVENT_WAKEUP_BIT);
            //talk stop
            xEventGroupClearBits(_g_afe_handle->afe_event, AFE_EVENT_VOICE_BIT);
        }
    } else {
        xEventGroupClearBits(_g_afe_handle->afe_event, AFE_EVENT_WAKEUP_BIT);
        xEventGroupClearBits(_g_afe_handle->afe_event, AFE_EVENT_VOICE_BIT);
    }
}

void feed_Task(void *arg)
{
    esp_afe_sr_iface_t *w_afe_iface = _g_afe_handle->w_afe_iface;
    esp_afe_sr_data_t *w_afe_data = _g_afe_handle->w_afe_data;

    esp_afe_sr_iface_t *v_afe_iface = _g_afe_handle->v_afe_iface;
    esp_afe_sr_data_t *v_afe_data = _g_afe_handle->v_afe_data;

    int w_audio_chunksize = w_afe_iface->get_feed_chunksize(w_afe_data);
    int w_nch = w_afe_iface->get_feed_channel_num(w_afe_data);

    int v_audio_chunksize = v_afe_iface->get_feed_chunksize(v_afe_data);
    int v_nch = v_afe_iface->get_feed_channel_num(v_afe_data);
    
    int16_t *w_buff = heap_caps_malloc(w_audio_chunksize * sizeof(int16_t) * w_nch, MALLOC_CAP_SPIRAM);
    if (!w_buff) {
        joyinside_log_err("OOM at alloc w_buff %d", w_audio_chunksize * sizeof(int16_t) * w_nch);
        vTaskDelete(NULL);
        return;
    }

    int16_t *v_buff = heap_caps_malloc(v_audio_chunksize * sizeof(int16_t) * v_nch, MALLOC_CAP_SPIRAM);
    if (!v_buff) {
        joyinside_log_err("OOM at alloc v_buff %d", v_audio_chunksize * sizeof(int16_t) * v_nch);
        free(w_buff);
        vTaskDelete(NULL);
        return;
    }
    //assert(i2s_buff);
    xEventGroupSetBits(_g_afe_handle->afe_event, AFE_EVENT_WAKEUP_BIT);

    joyinside_log_info("afe feed task running w feed_channel = %d, v feed_channel = %d.", w_nch, v_nch);

    esp_err_t ret = ESP_OK;
    while (_g_afe_handle->running) {
        EventBits_t bits = xEventGroupWaitBits(_g_afe_handle->afe_event, 
                AFE_EVENT_VOICE_BIT | AFE_EVENT_WAKEUP_BIT, pdFALSE, pdFALSE, portMAX_DELAY);
        //ret = esp_get_feed_data(true, i2s_buff, audio_chunksize * sizeof(int16_t) * feed_channel);
        if ( !_g_afe_handle->running ) {
            break;
        }
    
        if (bits & AFE_EVENT_WAKEUP_BIT) {
            ret = board_input_data(w_buff, w_audio_chunksize * sizeof(int16_t) * w_nch);
            if (ret == ESP_OK) {
                _g_afe_handle->w_afe_iface->feed(_g_afe_handle->w_afe_data, w_buff);
            } else {
                joyinside_log_err(">>>>>>>>busy...");
            }
        }

        if (bits & AFE_EVENT_VOICE_BIT) {
            ret = board_input_data(v_buff, v_audio_chunksize * sizeof(int16_t) * v_nch);
            if (ret == ESP_OK) {
                _g_afe_handle->v_afe_iface->feed(_g_afe_handle->v_afe_data, v_buff);
            } else {
                 joyinside_log_err(">>>>>>>>busy...22222");
            }
        }
    }

    if (w_buff) {
        free(w_buff);
        w_buff = NULL;
    }
    if (v_buff) {
        free(v_buff);
        v_buff = NULL;
    }
    vTaskDelete(NULL);
}

void w_detect_Task(void *arg)
{
    esp_afe_sr_iface_t *afe_iface = _g_afe_handle->w_afe_iface;
    esp_afe_sr_data_t *afe_data = _g_afe_handle->w_afe_data;

    int afe_chunksize = afe_iface->get_fetch_chunksize(afe_data);
    joyinside_log_info("wakeup detect task start, chunksize: %d\n", afe_chunksize);

    // modify wakenet detection threshold
    afe_iface->set_wakenet_threshold(afe_data, 1, 0.4); // set model1's threshold to 0.6
    afe_iface->set_wakenet_threshold(afe_data, 2, 0.6); // set model2's threshold to 0.6
    afe_iface->reset_wakenet_threshold(afe_data, 1);    // reset model1's threshold to default
    afe_iface->reset_wakenet_threshold(afe_data, 2);    // reset model2's threshold to default
    while ( _g_afe_handle->running ) {
        xEventGroupWaitBits(_g_afe_handle->afe_event, AFE_EVENT_WAKEUP_BIT, pdFALSE, pdFALSE, portMAX_DELAY);
        afe_fetch_result_t* res = afe_iface->fetch_with_delay(afe_data, portMAX_DELAY); 
        if (!res || res->ret_value == ESP_FAIL) {
            continue;
        }
        //board_output_data(res->data, res->data_size);
        if (res->wakeup_state == WAKENET_DETECTED) {

            joyinside_log_info("wakeword detected\n");
            set_talk_status(1);
            afe_audio_reset();
            //rb_write(_g_afe_handle->rb, (char *)res->data, afe_chunksize * 1 * sizeof(int16_t), pdMS_TO_TICKS(30));

            if (_g_afe_handle->status_cb) {
                _g_afe_handle->status_cb(AFE_STATUS_VAD_WAKEUPE, _g_afe_handle->user_ptr);
            }          
        }
    }
    vTaskDelete(NULL);
}

void v_detect_Task(void *arg)
{
#if 1
    esp_afe_sr_iface_t *afe_iface = _g_afe_handle->v_afe_iface;
    esp_afe_sr_data_t *afe_data = _g_afe_handle->v_afe_data;

    int afe_chunksize = afe_iface->get_fetch_chunksize(afe_data);
    joyinside_log_info("Voice detect task start, chunksize: %d\n", afe_chunksize);

    while ( _g_afe_handle->running ) {

        xEventGroupWaitBits(_g_afe_handle->afe_event, AFE_EVENT_VOICE_BIT, pdFALSE, pdFALSE, portMAX_DELAY);

        afe_fetch_result_t* res = afe_iface->fetch_with_delay(afe_data, portMAX_DELAY); 
        if (!res || res->ret_value == ESP_FAIL) {
            continue;
        }
        //board_output_data(res->data, res->data_size);
        if ((rb_bytes_available(_g_afe_handle->rb) >= (afe_chunksize * 1 * sizeof(int16_t)))) {
            rb_write(_g_afe_handle->rb, (char *)res->data, afe_chunksize * 1 * sizeof(int16_t), pdMS_TO_TICKS(300));
            if (rb_bytes_filled(_g_afe_handle->rb) >= 1920) { //60MS Frame size
                afe_audio_event_wakeup();
            }
        }
    }
    vTaskDelete(NULL);
#endif
}

int afe_audio_event_wakeup()
{
    if (!_g_afe_handle || !_g_afe_handle->afe_event) {
        joyinside_log_err("afe_audio_event_wakeup: not init.");
        return -1;
    }
    EventBits_t uxCurrentBits = xEventGroupGetBits(_g_afe_handle->afe_event);
    if ((uxCurrentBits & AFE_EVENT_SEND_BIT) == 0) {
        return xEventGroupSetBits(_g_afe_handle->afe_event, AFE_EVENT_SEND_BIT);
    }
    return 0;
}

int afe_audio_event_wait()
{
    if (!_g_afe_handle || !_g_afe_handle->afe_event) {
        joyinside_log_err("afe_audio_event_wait: not init.");
        return -1;
    }
    //joyinside_log_debug("!!!!!!!!!afe audio event wait wakeup.....");
    return xEventGroupWaitBits(_g_afe_handle->afe_event, AFE_EVENT_SEND_BIT, pdFALSE, pdFALSE, portMAX_DELAY);
}

int afe_audio_event_clear()
{
    if (!_g_afe_handle || !_g_afe_handle->afe_event) {
        joyinside_log_err("afe_audio_event_clear: not init.");
        return -1;
    }
    return xEventGroupClearBits(_g_afe_handle->afe_event, AFE_EVENT_SEND_BIT);
}

#define AUDIO_SAMPLE_RATE 16000
#define AUDIO_CHANNEL_BITS 16

void afe_init(afe_status_cb_t status_cb, void *user_ptr)
{
    //ESP_ERROR_CHECK(esp_board_init(AUDIO_SAMPLE_RATE, 1, AUDIO_CHANNEL_BITS));

    if (!_g_afe_handle) {
        _g_afe_handle = (afe_data_t *)malloc(sizeof(afe_data_t));
        if (!_g_afe_handle) {
            joyinside_log_err("OOM at alloc afe.");
            return;
        }
        memset(_g_afe_handle, 0x00, sizeof(afe_data_t));

        _g_afe_handle->enable = 1;

        _g_afe_handle->afe_event = xEventGroupCreate();
        if (!_g_afe_handle->afe_event) {
            joyinside_log_err("afe_event create error.");
            free(_g_afe_handle);
            _g_afe_handle = NULL;
            return;
        }
        
        #define CACHE_SEC 15
        _g_afe_handle->rb = rb_create(AUDIO_SAMPLE_RATE * (AUDIO_CHANNEL_BITS/8), CACHE_SEC);   // 4s ringbuf
        if (!_g_afe_handle->rb) {
            joyinside_log_err(">>Create auido ringbuf error.\n");
            vEventGroupDelete(_g_afe_handle->afe_event);
            _g_afe_handle->afe_event = NULL;
            free(_g_afe_handle);
            _g_afe_handle = NULL;
            return;
        }      

        srmodel_list_t *models = esp_srmodel_init("model");
        char *vad_model_name = NULL;
        if (models) {
            for (int i=0; i<models->num; i++) {
                if (strstr(models->model_name[i], ESP_WN_PREFIX) != NULL) {
                    joyinside_log_info("wakenet model in flash: %s\n", models->model_name[i]);
                }
                if (strstr(models->model_name[i], ESP_VADN_PREFIX) != NULL) {
                    joyinside_log_info("vadnet model in flash: %s\n", models->model_name[i]);
                    if (!vad_model_name) vad_model_name = models->model_name[i];
                }
            }
        }

        afe_config_t *afe_config = afe_config_init("MRNN", models, AFE_TYPE_SR, AFE_MODE_HIGH_PERF);
        afe_config->wakenet_init = true;
        afe_config->aec_init = true;
        afe_config->aec_mode = AEC_MODE_SR_HIGH_PERF;
        afe_config->aec_filter_length = 4;
        afe_config->afe_perferred_core = 1;
        afe_config->afe_perferred_priority = 3;
        afe_config->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;

        //afe_config->se_init = false;
        afe_config->vad_init = false;           // 是否在AFE流水线中初始化VAD，默认启用
        //afe_config->vad_min_noise_ms = 600;  // 噪声/静音段的最短持续时间（毫秒）
        //afe_config->vad_min_speech_ms = 128;  // 语音段的最短持续时间（毫秒）
        //afe_config->vad_delay_ms = 64;       // VAD首帧触发到语音首帧数据的延迟量
        //afe_config->vad_mode = VAD_MODE_0;    // 模式值越大，语音触发概率越高
        // print/modify wake word model. 
        //afe_config->ns_init = true;

        if (afe_config->wakenet_model_name) {
            joyinside_log_info("wakeword model in AFE config: %s\n", afe_config->wakenet_model_name);
        }
        if (afe_config->wakenet_model_name_2) {
            joyinside_log_info("wakeword model2 in AFE config: %s\n", afe_config->wakenet_model_name_2);
        }

        esp_afe_sr_iface_t *afe_iface = esp_afe_handle_from_config(afe_config);
        if (!afe_iface) {
            joyinside_log_err("esp_afe_handle_from_config error.");
        }
        _g_afe_handle->w_afe_data = afe_iface->create_from_config(afe_config);
        _g_afe_handle->w_afe_iface = afe_iface;
        //afe_iface->destroy(afe_data);
        //afe_config_free(afe_config);

        
        _g_afe_handle->status_cb = status_cb;
        _g_afe_handle->user_ptr = user_ptr;
        _g_afe_handle->silence_times = 200; //

#if 1
        //voice model process.
        afe_config_t *v_afe_config = afe_config_init("MRNN", NULL, AFE_TYPE_VC, AFE_MODE_HIGH_PERF);
        
        v_afe_config->wakenet_init = false;
        v_afe_config->se_init = false;

        v_afe_config->aec_init = true;
        v_afe_config->aec_mode = AEC_MODE_VOIP_HIGH_PERF;
        v_afe_config->agc_init = false;
        v_afe_config->afe_linear_gain = 4.2;
        //v_afe_config->afe_linear_gain = 1.8;
        v_afe_config->ns_init = false;
        v_afe_config->vad_init = false;
        v_afe_config->vad_mode = VAD_MODE_0;
        v_afe_config->afe_ringbuf_size = 200;

        #if 0
        if ( !vad_model_name ) {
            vad_model_name = esp_srmodel_filter(models, ESP_VADN_PREFIX, NULL);
        }
        if (vad_model_name) {
            v_afe_config->vad_model_name = vad_model_name;
        }
        #endif
        v_afe_config->vad_min_speech_ms = 64;
        v_afe_config->vad_min_noise_ms = 1000; //不能小于600ms，否则云端vad识别不到结束，会导致没有响应
        v_afe_config->vad_delay_ms = 256;
        v_afe_config->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;

        _g_afe_handle->v_afe_iface = esp_afe_handle_from_config(v_afe_config);
        _g_afe_handle->v_afe_data = _g_afe_handle->v_afe_iface->create_from_config(v_afe_config);     
        //afe_config_free(v_afe_config);   
#endif

        joyinside_log_info(">>>>>>>>>>>>>>>afe init...");
    }

    if (_g_afe_handle->running == 0) {
        _g_afe_handle->running = 1;
        xTaskCreatePinnedToCoreWithCaps(feed_Task, "afe_f", 8 * 1024, NULL, 3, NULL, 0, MALLOC_CAP_SPIRAM);
        xTaskCreatePinnedToCoreWithCaps(w_detect_Task, "wake_d", 8 * 1024, NULL, 3, NULL, 1, MALLOC_CAP_SPIRAM);
        xTaskCreatePinnedToCoreWithCaps(v_detect_Task, "voice_d", 8 * 1024, NULL, 3, NULL, 1, MALLOC_CAP_SPIRAM);
        //xTaskCreatePinnedToCore(feed_Task, "afe_f", 8 * 1024, NULL, 3, NULL, 1);
        //xTaskCreatePinnedToCore(w_detect_Task, "wake_d", 4 * 1024, NULL, 3, NULL, 1);
        //xTaskCreatePinnedToCore(v_detect_Task, "voice_d", 4 * 1024, NULL, 3, NULL, 1);
    }
    //xTaskCreatePinnedToCore(feed_Task, "feed", 3 * 1024, (void*)afe_data, 13, NULL, 0);
    //xTaskCreatePinnedToCore(detect_Task, "detect", 3 * 1024, (void*)afe_data, 13, NULL, 1);
    //joyinside_event_register(JOYINSIDE_WAKEUP_EVENT, wake_up_process, wakeup_params);
    return;
}

void afe_audio_reset()
{
    if (_g_afe_handle && _g_afe_handle->rb) {
        rb_reset(_g_afe_handle->rb);
    }
}

int get_afe_data_size() 
{
    if (!_g_afe_handle || !_g_afe_handle->rb) {
        return 0;
    }
    return rb_bytes_filled(_g_afe_handle->rb);
}

int get_afe_audio(char *buf, int len, int timeout_ms)
{
    if (!_g_afe_handle || !_g_afe_handle->rb) {
        return 0;
    }
    return rb_read(_g_afe_handle->rb, buf, len, pdMS_TO_TICKS(timeout_ms*10));
}

void afe_finish()
{
    if (!_g_afe_handle) {
        return;
    }
    _g_afe_handle->running = 0;
    _g_afe_handle->talk = 0;

    rb_destroy(_g_afe_handle->rb);

    if (_g_afe_handle->afe_event) {
        vEventGroupDelete(_g_afe_handle->afe_event);
        _g_afe_handle->afe_event = NULL;
    }
    
    //afe_iface->destroy(afe_data);
    _g_afe_handle->w_afe_iface->destroy(_g_afe_handle->w_afe_data);
    _g_afe_handle->v_afe_iface->destroy(_g_afe_handle->v_afe_data);

    free(_g_afe_handle);
    _g_afe_handle = NULL;
}
