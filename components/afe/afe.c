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


#include "board.h"
//#include "esp_board_init.h"

#include "joyinside_log.h"

//#include "state.h"
#include "joyinside_event.h"
#include "afe.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"

#include "opus_encodec_decodec.h"
#include "protocol.h"

#include "wifi_manager.h"
#include "prox_wakeup_udp.h"
#include "prox_wakeup_mic.h"

typedef struct {
    esp_afe_sr_iface_t *w_afe_iface;
    esp_afe_sr_data_t *w_afe_data;

    esp_afe_sr_iface_t *v_afe_iface;
    esp_afe_sr_data_t *v_afe_data;

    afe_status_cb_t status_cb;
    void *user_ptr;

    uint8_t capture:1;              //正在对话中
    uint8_t running:1;              //整体运行
    uint8_t enable:1;
    //uint8_t revert:5;

    EventGroupHandle_t afe_event;

} afe_data_t;

#define AFE_EVENT_WAKEUP_BIT    (1 << 0)
#define AFE_EVENT_VOICE_BIT     (1 << 1)

static afe_data_t *_g_afe = NULL;

extern bool multi_dialogue_is_enable();
extern bool get_chat_status();

int get_capture_status()
{
    return _g_afe?_g_afe->capture:0;
}

void set_capture_status(uint16_t capture)
{
    joyinside_log_info(">>>>>>>>set capture status: %d", capture);
    if ( !_g_afe ) {
        return;
    }
    _g_afe->capture = capture?1:0;
    if (_g_afe->enable == 0) {
        //Just record the capture status
        return;
    }
    if (multi_dialogue_is_enable()) {    
        if (capture) {
            xEventGroupClearBits(_g_afe->afe_event, AFE_EVENT_WAKEUP_BIT);
            xEventGroupSetBits(_g_afe->afe_event, AFE_EVENT_VOICE_BIT);
        } else {
            //capture is false, need to check
            xEventGroupSetBits(_g_afe->afe_event, AFE_EVENT_WAKEUP_BIT);
            //capture stop
            xEventGroupClearBits(_g_afe->afe_event, AFE_EVENT_VOICE_BIT);
        }
    } else {
        if (get_chat_status()) {
            if (capture) {
                protocol_write_talk_status(UART_CHAT_INPUT);
            } else {
                protocol_write_talk_status(UART_CHAT_OUTPUT);
            }
        }
    }
}

void afe_enable(bool enable)
{
    if (!_g_afe) {
        return;
    }
    joyinside_log_debug(">>>>>afe enable %s.", enable?"true":"false");
    _g_afe->enable = enable?1:0;
    if (enable) {
        if (_g_afe->capture) {
            xEventGroupClearBits(_g_afe->afe_event, AFE_EVENT_WAKEUP_BIT);
            xEventGroupSetBits(_g_afe->afe_event, AFE_EVENT_VOICE_BIT);
        } else {
            //talk is false, need to check
            xEventGroupSetBits(_g_afe->afe_event, AFE_EVENT_WAKEUP_BIT);
            //talk stop
            xEventGroupClearBits(_g_afe->afe_event, AFE_EVENT_VOICE_BIT);
        }
    } else {
        xEventGroupClearBits(_g_afe->afe_event, AFE_EVENT_WAKEUP_BIT);
        xEventGroupClearBits(_g_afe->afe_event, AFE_EVENT_VOICE_BIT);
    }
}

void feed_Task(void *arg)
{
    esp_afe_sr_iface_t *w_afe_iface = _g_afe->w_afe_iface;
    esp_afe_sr_data_t *w_afe_data = _g_afe->w_afe_data;
    int w_audio_chunksize = w_afe_iface->get_feed_chunksize(w_afe_data);
    int w_nch = w_afe_iface->get_feed_channel_num(w_afe_data);
    int16_t *w_buff = heap_caps_malloc(w_audio_chunksize * sizeof(int16_t) * w_nch, MALLOC_CAP_SPIRAM);
    if (!w_buff) {
        joyinside_log_err("OOM at alloc w_buff %d", w_audio_chunksize * sizeof(int16_t) * w_nch);
        vTaskDelete(NULL);
        return;
    }

    int v_audio_chunksize = 0;
    int v_nch = 0;
    esp_afe_sr_iface_t *v_afe_iface = NULL;
    esp_afe_sr_data_t *v_afe_data = NULL;
    int16_t *v_buff = NULL;
    if (multi_dialogue_is_enable()) {
        v_afe_iface = _g_afe->v_afe_iface;
        v_afe_data = _g_afe->v_afe_data;
        v_audio_chunksize = v_afe_iface->get_feed_chunksize(v_afe_data);
        v_nch = v_afe_iface->get_feed_channel_num(v_afe_data);
        v_buff = heap_caps_malloc(v_audio_chunksize * sizeof(int16_t) * v_nch, MALLOC_CAP_SPIRAM);
        if (!v_buff) {
            joyinside_log_err("OOM at alloc v_buff %d", v_audio_chunksize * sizeof(int16_t) * v_nch);
            free(w_buff);
            vTaskDelete(NULL);
            return;
        }
    }
    //assert(i2s_buff);
    xEventGroupSetBits(_g_afe->afe_event, AFE_EVENT_WAKEUP_BIT);
    xEventGroupClearBits(_g_afe->afe_event, AFE_EVENT_VOICE_BIT);

    joyinside_log_info("afe feed task running w feed_channel = %d, v feed_channel = %d.", w_nch, v_nch);
    joyinside_log_info("v_audio_chunksize = %d, w_audio_chunksize = %d.", v_audio_chunksize, w_audio_chunksize);

    esp_err_t ret = ESP_OK;
    while (_g_afe->running) {
        if (!multi_dialogue_is_enable()) {
            xEventGroupClearBits(_g_afe->afe_event, AFE_EVENT_VOICE_BIT);
            xEventGroupSetBits(_g_afe->afe_event, AFE_EVENT_WAKEUP_BIT);
        }
        EventBits_t bits = xEventGroupWaitBits(_g_afe->afe_event, 
                AFE_EVENT_VOICE_BIT | AFE_EVENT_WAKEUP_BIT, pdFALSE, pdFALSE, portMAX_DELAY);
        //ret = esp_get_feed_data(true, i2s_buff, audio_chunksize * sizeof(int16_t) * feed_channel);
        if ( !_g_afe->running ) {
            break;
        }
        
        if (bits & AFE_EVENT_WAKEUP_BIT) {
            //joyinside_log_debug(">>>>>>wakeup ....");
            ret = board_input_data(w_buff, w_audio_chunksize * sizeof(int16_t) * w_nch);
            if (ret == ESP_OK) {
                prox_wakeup_mic_update_rms(w_buff, (w_audio_chunksize * w_nch), w_nch);
                ret = _g_afe->w_afe_iface->feed(_g_afe->w_afe_data, w_buff);
                if ( ret < (w_audio_chunksize)) {
                    vTaskDelay(pdMS_TO_TICKS(20*10));
                    joyinside_log_warn("feed  w...busy: %d(%d)", ret, w_audio_chunksize);
                }
            } else {
                joyinside_log_err("Can't get the wakeup pcm data.");
                vTaskDelay(pdMS_TO_TICKS(20*10));
            }
        }

        if (bits & AFE_EVENT_VOICE_BIT) {
            //joyinside_log_debug(">>>>>>voice ....");
            ret = board_input_data(v_buff, v_audio_chunksize * sizeof(int16_t) * v_nch);
            if (ret == ESP_OK) {
                ret = _g_afe->v_afe_iface->feed(_g_afe->v_afe_data, v_buff);
                if (ret < v_audio_chunksize) {
                    vTaskDelay(pdMS_TO_TICKS(20*10));
                    joyinside_log_warn("feed  v...busy. %d", ret);
                }
            } else {
                joyinside_log_err("Can't get the voice pcm data.");
                vTaskDelay(pdMS_TO_TICKS(20*10));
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

static void wakeup_det_result_cb(bool need_wakeup)
{
    joyinside_log_info("wakeup result:%d\n", need_wakeup);
    if (need_wakeup) {
        if (_g_afe->status_cb) {
            _g_afe->status_cb(AFE_STATUS_VAD_WAKEUPE, _g_afe->user_ptr);
        } 
    }
}

void w_detect_Task(void *arg)
{
    esp_afe_sr_iface_t *afe_iface = _g_afe->w_afe_iface;
    esp_afe_sr_data_t *afe_data = _g_afe->w_afe_data;

    int afe_chunksize = afe_iface->get_fetch_chunksize(afe_data);
    joyinside_log_info("wakeup detect task start, chunksize: %d\n", afe_chunksize);

    // modify wakenet detection threshold
    afe_iface->set_wakenet_threshold(afe_data, 1, 0.6); // set model1's threshold to 0.6
    afe_iface->set_wakenet_threshold(afe_data, 2, 0.6); // set model2's threshold to 0.6
    afe_iface->reset_wakenet_threshold(afe_data, 1);    // reset model1's threshold to default
    afe_iface->reset_wakenet_threshold(afe_data, 2);    // reset model2's threshold to default
    while ( _g_afe->running ) {
        if (multi_dialogue_is_enable())
            xEventGroupWaitBits(_g_afe->afe_event, AFE_EVENT_WAKEUP_BIT, pdFALSE, pdFALSE, portMAX_DELAY);
        afe_fetch_result_t* res = afe_iface->fetch_with_delay(afe_data, portMAX_DELAY); 
        if (!res || res->ret_value == ESP_FAIL) {
            continue;
        }
        //board_output_data(res->data, res->data_size);
        if (res->wakeup_state == WAKENET_DETECTED) {
            joyinside_log_info("wakeword detected\n");
            if (wifi_manager_is_connected()) {
                prox_wakeup_udp_set_local_rms(PROX_DEV_TYPE_S3_MODULE, true, prox_wakeup_mic_get_fixed_rms());
                prox_wakeup_udp_start_det_window(wakeup_det_result_cb);
            } else {
                #if 0
                set_capture_status(1);
                opus_encode_pcm_reset();
                #endif
                
                if (_g_afe->status_cb) {
                    _g_afe->status_cb(AFE_STATUS_VAD_WAKEUPE, _g_afe->user_ptr);
                }       
            }     
        } else {
            //joyinside_log_debug(">>>>>>>");
        }

        if (!multi_dialogue_is_enable() && get_capture_status()) {
            if (opus_encode_pcm((uint8_t *)res->data, res->data_size) != JOYINSIDE_OK) {
                joyinside_log_warn("Put to the pcm to encodec opus error. drop this pcm data, len: %d", res->data_size);
            }
        }
    }
    vTaskDelete(NULL);
}

void v_detect_Task(void *arg)
{
#if 1
    esp_afe_sr_iface_t *afe_iface = _g_afe->v_afe_iface;
    esp_afe_sr_data_t *afe_data = _g_afe->v_afe_data;

    int afe_chunksize = afe_iface->get_fetch_chunksize(afe_data);
    joyinside_log_info("Voice detect task start, chunksize: %d\n", afe_chunksize);

    while ( _g_afe->running ) {

        xEventGroupWaitBits(_g_afe->afe_event, AFE_EVENT_VOICE_BIT, pdFALSE, pdFALSE, portMAX_DELAY);

        afe_fetch_result_t* res = afe_iface->fetch_with_delay(afe_data, portMAX_DELAY); 
        if (!res || res->ret_value == ESP_FAIL) {
            continue;
        }
        if (1 || res->vad_state == VAD_SPEECH) {
            //board_output_data(res->data, res->data_size);
            //joyinside_log_debug(">>>need encode pcm size: %d", res->data_size);
            if (opus_encode_pcm((uint8_t *)res->data, res->data_size) != JOYINSIDE_OK) {
                joyinside_log_warn("Put to the pcm to encodec opus error. drop this pcm data, len: %d", res->data_size);
            }
        }
    }
    vTaskDelete(NULL);
#endif
}

void afe_init(afe_status_cb_t status_cb, void *user_ptr)
{
    if (!_g_afe) {
        _g_afe = (afe_data_t *)malloc(sizeof(afe_data_t));
        if (!_g_afe) {
            joyinside_log_err("OOM at alloc afe.");
            return;
        }
        memset(_g_afe, 0x00, sizeof(afe_data_t));
        
        _g_afe->enable = 1;
        _g_afe->afe_event = xEventGroupCreate();
        if (!_g_afe->afe_event) {
            joyinside_log_err("afe_event create error.");
            free(_g_afe);
            _g_afe = NULL;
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

        afe_config_t *afe_config = afe_config_init("MRMN", models, AFE_TYPE_SR, AFE_MODE_HIGH_PERF);
        afe_config->wakenet_init = true;
        afe_config->aec_init = true;
        afe_config->aec_mode = AEC_MODE_SR_HIGH_PERF;
        afe_config->aec_filter_length = 4;
        afe_config->afe_perferred_core = 1;
        afe_config->afe_perferred_priority = 3;

        afe_config->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;

        afe_config->agc_init = true;
        afe_config->agc_compression_gain_db = 7;
        afe_config->agc_target_level_dbfs = 6;
        afe_config->afe_linear_gain = 3;

        afe_config->ns_init = false;

        //afe_config->se_init = false;
        afe_config->vad_init = false;           // 是否在AFE流水线中初始化VAD，默认启用
        //afe_config->vad_min_noise_ms = 600;  // 噪声/静音段的最短持续时间（毫秒）
        //afe_config->vad_min_speech_ms = 128;  // 语音段的最短持续时间（毫秒）
        //afe_config->vad_delay_ms = 64;       // VAD首帧触发到语音首帧数据的延迟量
        //afe_config->vad_mode = VAD_MODE_0;    // 模式值越大，语音触发概率越高
        // print/modify wake word model. 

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
        _g_afe->w_afe_data = afe_iface->create_from_config(afe_config);
        _g_afe->w_afe_iface = afe_iface;
        //afe_iface->destroy(afe_data);
        //afe_config_free(afe_config);

        _g_afe->status_cb = status_cb;
        _g_afe->user_ptr = user_ptr;

        if (multi_dialogue_is_enable()) {
            //voice model process.
            afe_config_t *v_afe_config = afe_config_init("MRMN", NULL, AFE_TYPE_VC, AFE_MODE_HIGH_PERF);
            
            v_afe_config->afe_perferred_core = 1;
            v_afe_config->afe_perferred_priority = 3;

            v_afe_config->wakenet_init = false;
            v_afe_config->se_init = false;

            v_afe_config->aec_init = true;
            v_afe_config->aec_mode = AEC_MODE_VOIP_HIGH_PERF;
            v_afe_config->agc_init = true;
            v_afe_config->agc_compression_gain_db = 7;
            v_afe_config->agc_target_level_dbfs = 6;
            v_afe_config->afe_linear_gain = 3;

            v_afe_config->ns_init = false;
#ifdef CONFIG_VENDOR_MEILING
            v_afe_config->ns_init = true;
#endif

            v_afe_config->vad_init = false;
            v_afe_config->vad_mode = VAD_MODE_0;
            v_afe_config->afe_ringbuf_size = 200;

            v_afe_config->vad_min_speech_ms = 64;
            v_afe_config->vad_min_noise_ms = 1000; //不能小于600ms，否则云端vad识别不到结束，会导致没有响应
            v_afe_config->vad_delay_ms = 256;
            v_afe_config->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;

            _g_afe->v_afe_iface = esp_afe_handle_from_config(v_afe_config);
            _g_afe->v_afe_data = _g_afe->v_afe_iface->create_from_config(v_afe_config);

        //afe_config_free(v_afe_config);
        }
        joyinside_log_info("afe init.");
    }

    if (_g_afe->running == 0) {
        _g_afe->running = 1;
        xTaskCreatePinnedToCoreWithCaps(feed_Task, "afe_f", 8 * 1024, NULL, 2, NULL, 1, MALLOC_CAP_SPIRAM);
        xTaskCreatePinnedToCoreWithCaps(w_detect_Task, "wake_d", 8 * 1024, NULL, 3, NULL, 0, MALLOC_CAP_SPIRAM);
        if (multi_dialogue_is_enable()) {
            xTaskCreatePinnedToCoreWithCaps(v_detect_Task, "voice_d", 8 * 1024, NULL, 4, NULL, 0, MALLOC_CAP_SPIRAM);
        }
    }
    return;
}

void afe_finish()
{
    if (!_g_afe) {
        return;
    }
    _g_afe->running = 0;
    _g_afe->capture = 0;

    if (_g_afe->afe_event) {
        vEventGroupDelete(_g_afe->afe_event);
        _g_afe->afe_event = NULL;
    }
    
    //afe_iface->destroy(afe_data);
    _g_afe->w_afe_iface->destroy(_g_afe->w_afe_data);
    _g_afe->v_afe_iface->destroy(_g_afe->v_afe_data);

    free(_g_afe);
    _g_afe = NULL;
}
