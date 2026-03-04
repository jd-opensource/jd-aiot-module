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
#include "esp_board_init.h"
#include "model_path.h"
#include "string.h"
#include "ringbuf.h"

#include "joyinside_log.h"

//#include "state.h"
#include "joyinside_event.h"
#include "afe.h"

typedef struct {
    esp_afe_sr_iface_t *afe_iface;
    esp_afe_sr_data_t *afe_data;

    //esp_afe_sr_iface_t *sr_afe_iface;
    //esp_afe_sr_data_t *sr_afe_data;
    
    ringbuf_handle_t rb;
    afe_status_cb_t status_cb;
    void *user_ptr;

    uint16_t silence_times;
    uint16_t talk;              //正在对话中
    uint8_t running:1;          //整体运行
    uint8_t enable:1;           //音频采集Enable
    uint8_t revert:6;

    EventGroupHandle_t afe_event;

} afe_data_t;

#define AFE_EVENT_BIT 1

static afe_data_t *_g_afe_handle = NULL;

int get_talk_status()
{
    return _g_afe_handle?_g_afe_handle->talk:0;
}

void set_talk_status(uint16_t talk)
{
    if ( _g_afe_handle ) {
        _g_afe_handle->talk = talk;
        if (_g_afe_handle->afe_iface) {
            if (talk) {
                //afe_disable_wakenet(_g_afe_handle->afe_iface);
                joyinside_log_info("disabel wakenet.");
                _g_afe_handle->afe_iface->disable_wakenet(_g_afe_handle->afe_data);
            } else {
                joyinside_log_info("enable wakenet.");
                _g_afe_handle->afe_iface->enable_wakenet(_g_afe_handle->afe_data);
            }
        }
    }
}

void set_mic_status(uint8_t mic)
{
    if (_g_afe_handle) {
        _g_afe_handle->enable = mic?1:0;
    }
}

void feed_Task(void *arg)
{
    esp_afe_sr_iface_t *afe_iface = _g_afe_handle->afe_iface;
    esp_afe_sr_data_t *afe_data = _g_afe_handle->afe_data;

    int audio_chunksize = afe_iface->get_feed_chunksize(afe_data);
    int nch = afe_iface->get_feed_channel_num(afe_data);
    int feed_channel = esp_get_feed_channel();
    assert(nch==feed_channel);
    
    int16_t *i2s_buff = malloc(audio_chunksize * sizeof(int16_t) * feed_channel);
    assert(i2s_buff);
    esp_err_t ret = ESP_OK;
    while (_g_afe_handle->running) {
        ret = esp_get_feed_data(true, i2s_buff, audio_chunksize * sizeof(int16_t) * feed_channel);
        if (ret == ESP_OK) {
            if (_g_afe_handle->enable ) {
                afe_iface->feed(afe_data, i2s_buff);
                //joyinside_log_debug("feed:::: >>>>>>>>>>>>");
            } else {
                
            }
        } else {
            joyinside_log_warn("get_feed data error....: %d\n", ret);
        }
    }
    if (i2s_buff) {
        free(i2s_buff);
        i2s_buff = NULL;
    }
    vTaskDelete(NULL);
}

void detect_Task(void *arg)
{
    esp_afe_sr_iface_t *afe_iface = _g_afe_handle->afe_iface;
    esp_afe_sr_data_t *afe_data = _g_afe_handle->afe_data;

    int afe_chunksize = afe_iface->get_fetch_chunksize(afe_data);
    joyinside_log_info("Voice detect task start, chunksize: %d\n", afe_chunksize);

    // modify wakenet detection threshold
    #if 1
    afe_iface->set_wakenet_threshold(afe_data, 1, 0.4); // set model1's threshold to 0.6
    afe_iface->set_wakenet_threshold(afe_data, 2, 0.4); // set model2's threshold to 0.6
    afe_iface->reset_wakenet_threshold(afe_data, 1);    // reset model1's threshold to default
    afe_iface->reset_wakenet_threshold(afe_data, 2);    // reset model2's threshold to default
    #endif
    while ( _g_afe_handle->running ) {
        afe_fetch_result_t* res = afe_iface->fetch(afe_data); 
        if (!res || res->ret_value == ESP_FAIL) {
            continue;
        }

        if (res->wakeup_state == WAKENET_DETECTED) {
            joyinside_log_info("wakeword detected\n");
            //rb_reset(_g_afe_handle->rb);
            set_talk_status(1);
            if (_g_afe_handle->status_cb) {
                _g_afe_handle->status_cb(AFE_STATUS_VAD_WAKEUPE, _g_afe_handle->user_ptr);
            }
        }
        #if 1
        if ( _g_afe_handle->talk > 0) {
            if (0 && (res->vad_state == VAD_SILENCE) ) { //唤醒状态下，且数据为noice的情况下进入
                if (_g_afe_handle->talk ++ > _g_afe_handle->silence_times) {    
                    joyinside_log_info("voice vad silence times max %d, stop talk.", _g_afe_handle->silence_times);
                    //_g_afe_handle->talk = 0;
                    if (_g_afe_handle->status_cb) {
                        _g_afe_handle->status_cb(AFE_STATUS_VAD_SILENCE, _g_afe_handle->user_ptr);
                    }
                }
            } else {
                if (1 || ( res->vad_state == VAD_SPEECH ) ) {
                    //esp_audio_play((int16_t *)res->data, afe_chunksize * 1 * sizeof(int16_t), 0);
                    if ((rb_bytes_available(_g_afe_handle->rb) >= (afe_chunksize * 1 * sizeof(int16_t)))) {
                            rb_write(_g_afe_handle->rb, (char *)res->data, afe_chunksize * 1 * sizeof(int16_t), 30/portTICK_PERIOD_MS);
                            if (rb_bytes_filled(_g_afe_handle->rb) >= 1920) { //60MS Frame size
                                afe_audio_event_wakeup();
                            }
                    }
                } else {
                    //joyinside_log_verbose("VVVV! get afe data slow!!!\n");
                }
            }
        }
        #endif
        //joyinside_log_debug("vad state: %s\n", res->vad_state==VAD_SILENCE ? "noise" : "speech");
    }
    vTaskDelete(NULL);
}

int afe_audio_event_wakeup()
{
    if (!_g_afe_handle || !_g_afe_handle->afe_event) {
        joyinside_log_err("afe_audio_event_wakeup: not init.");
        return -1;
    }
    EventBits_t uxCurrentBits = xEventGroupGetBits(_g_afe_handle->afe_event);
    if ((uxCurrentBits & AFE_EVENT_BIT) == 0) {
        //joyinside_log_debug("!!!!!!!!!afe audio event wakeup.....");
        return xEventGroupSetBits(_g_afe_handle->afe_event, AFE_EVENT_BIT);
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
    return xEventGroupWaitBits(_g_afe_handle->afe_event, AFE_EVENT_BIT, pdFALSE, pdTRUE, portMAX_DELAY);
}

int afe_audio_event_clear()
{
    if (!_g_afe_handle || !_g_afe_handle->afe_event) {
        joyinside_log_err("afe_audio_event_clear: not init.");
        return -1;
    }
    return xEventGroupClearBits(_g_afe_handle->afe_event, AFE_EVENT_BIT);
}

#define AUDIO_SAMPLE_RATE 16000
#define AUDIO_CHANNEL_BITS 16

void afe_init(afe_status_cb_t status_cb, void *user_ptr)
{
    if (_g_afe_handle) {
        joyinside_log_err(">>>>afe has init.");
        return;
    }
    joyinside_log_info("afe start init.");

    if (!_g_afe_handle) {
        _g_afe_handle = (afe_data_t *)malloc(sizeof(afe_data_t));
        if (!_g_afe_handle) {
            joyinside_log_err("OOM at alloc afe.");
            return;
        }
        memset(_g_afe_handle, 0x00, sizeof(afe_data_t));

        _g_afe_handle->afe_event = xEventGroupCreate();
        if (!_g_afe_handle->afe_event) {
            joyinside_log_err("afe_event create error.");
            free(_g_afe_handle);
            _g_afe_handle = NULL;
            return;
        }
        
        #define CACHE_SEC 30
        _g_afe_handle->rb = rb_create(AUDIO_SAMPLE_RATE * (AUDIO_CHANNEL_BITS/8) * CACHE_SEC, 1);   // 4s ringbuf
        if (!_g_afe_handle->rb) {
            joyinside_log_err(">>Create auido ringbuf error.\n");
            vEventGroupDelete(_g_afe_handle->afe_event);
            _g_afe_handle->afe_event = NULL;
            free(_g_afe_handle);
            _g_afe_handle = NULL;
            return;
        }      

        srmodel_list_t *models = esp_srmodel_init("model");
        if (models) {
            for (int i=0; i<models->num; i++) {
                if (strstr(models->model_name[i], ESP_WN_PREFIX) != NULL) {
                    joyinside_log_info("wakenet model in flash: %s\n", models->model_name[i]);
                }
            }
        }

        //afe_config_t *afe_config = afe_config_init(esp_get_input_format(), models, AFE_TYPE_SR, AFE_MODE_LOW_COST);
        afe_config_t *afe_config = afe_config_init(esp_get_input_format(), models, AFE_TYPE_SR, AFE_MODE_LOW_COST);
        afe_config->aec_init = true;
        afe_config->aec_mode = AEC_MODE_VOIP_LOW_COST;
        afe_config->aec_filter_length = 4;

        afe_config->afe_perferred_core = 1;
        afe_config->afe_perferred_priority = 3;
        afe_config->afe_linear_gain = 3.5;
        afe_config->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;

        afe_config->wakenet_mode = DET_MODE_95;
        afe_config->wakenet_init = true;

        afe_config->vad_init = false;           // 是否在AFE流水线中初始化VAD，默认启用
        afe_config->vad_min_noise_ms = 1200;  // 噪声/静音段的最短持续时间（毫秒）
        afe_config->vad_min_speech_ms = 128;  // 语音段的最短持续时间（毫秒）
        afe_config->vad_delay_ms = 64;       // VAD首帧触发到语音首帧数据的延迟量
        afe_config->vad_mode = VAD_MODE_0;    // 模式值越大，语音触发概率越高
        // print/modify wake word model. 

        afe_config->ns_init = false;

        afe_config->agc_init = false;
        afe_config->agc_compression_gain_db = 20;

        if (afe_config->wakenet_model_name) {
            joyinside_log_info("wakeword model in AFE config: %s\n", afe_config->wakenet_model_name);
        }
        if (afe_config->wakenet_model_name_2) {
            joyinside_log_info("wakeword model in AFE config: %s\n", afe_config->wakenet_model_name_2);
        }

        esp_afe_sr_iface_t *afe_iface = esp_afe_handle_from_config(afe_config);
        _g_afe_handle->afe_data = afe_iface->create_from_config(afe_config);
        //afe_iface->destroy(afe_data);
        afe_config_free(afe_config);
        _g_afe_handle->afe_iface = afe_iface;

        _g_afe_handle->status_cb = status_cb;
        _g_afe_handle->user_ptr = user_ptr;
        _g_afe_handle->silence_times = 200; //
    }

    _g_afe_handle->enable = 1;

    if (_g_afe_handle->running == 0) {
        _g_afe_handle->running = 1;
        xTaskCreatePinnedToCore(feed_Task, "afe_f", 8 * 1024, NULL, 5, NULL, 0);
        xTaskCreatePinnedToCore(detect_Task, "afe_d", 8 * 1024, NULL, 6, NULL, 1);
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
    return rb_read(_g_afe_handle->rb, buf, len, timeout_ms/portTICK_PERIOD_MS);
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
    _g_afe_handle->afe_iface->destroy(_g_afe_handle->afe_data);


    free(_g_afe_handle);
    _g_afe_handle = NULL;
}
