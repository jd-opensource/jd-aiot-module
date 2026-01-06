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
#include "esp_wn_iface.h"
#include "esp_wn_models.h"
#include "esp_afe_sr_models.h"
#include "esp_mn_iface.h"
#include "esp_mn_models.h"
#include "esp_board_init.h"
#include "model_path.h"
#include "string.h"
#include "ringbuf.h"

//#include "state.h"
#include "joyinside_event.h"
#include "afe.h"

//int detect_flag = 0;
static const esp_afe_sr_iface_t *afe_handle = NULL;
static ringbuf_handle_t __rb_data = NULL;

static volatile uint8_t task_flag = 0;
static volatile uint8_t talk_flag = 0;
static volatile uint8_t mic_flag = 1;

int get_talk_status()
{
    return talk_flag;
}

void set_talk_status(uint8_t talk)
{
    talk_flag = talk;
}

void set_mic_status(uint8_t mic)
{
    mic_flag = mic;
}

void feed_Task(void *arg)
{
    esp_afe_sr_data_t *afe_data = arg;
    int audio_chunksize = afe_handle->get_feed_chunksize(afe_data);
    int nch = afe_handle->get_feed_channel_num(afe_data);
    int feed_channel = esp_get_feed_channel();
    assert(nch==feed_channel);
    int16_t *i2s_buff = malloc(audio_chunksize * sizeof(int16_t) * feed_channel);
    assert(i2s_buff);

    while (task_flag) {
        esp_get_feed_data(true, i2s_buff, audio_chunksize * sizeof(int16_t) * feed_channel);
        if (mic_flag)
            afe_handle->feed(afe_data, i2s_buff);
    }
    if (i2s_buff) {
        free(i2s_buff);
        i2s_buff = NULL;
    }
    vTaskDelete(NULL);
}

void detect_Task(void *arg)
{
    esp_afe_sr_data_t *afe_data = arg;
    int afe_chunksize = afe_handle->get_fetch_chunksize(afe_data);
    printf("------------detect start--------afe_chunksize %d----\n", afe_chunksize);

    // modify wakenet detection threshold
    afe_handle->set_wakenet_threshold(afe_data, 1, 0.6); // set model1's threshold to 0.6
    afe_handle->set_wakenet_threshold(afe_data, 2, 0.6); // set model2's threshold to 0.6
    afe_handle->reset_wakenet_threshold(afe_data, 1);    // reset model1's threshold to default
    afe_handle->reset_wakenet_threshold(afe_data, 2);    // reset model2's threshold to default
    while (task_flag) {
        afe_fetch_result_t* res = afe_handle->fetch(afe_data); 
        if (!res || res->ret_value == ESP_FAIL) {
            printf("fetch error!\n");
            continue;
            //break;
        }
        // printf("vad state: %d\n", res->vad_state);

        if (res->wakeup_state == WAKENET_DETECTED) {
            printf("wakeword detected\n");
	        printf("model index:%d, word index:%d\n", res->wakenet_model_index, res->wake_word_index);
            printf("-----------LISTENING-----------\n");
            //player auido
            joyinside_set_event(JOYINSIDE_WAKEUP_EVENT);
            talk_flag = 1;
            rb_reset(__rb_data);
        }

        if (talk_flag > 0 ) {
            if (res->vad_state == VAD_SILENCE ) { //唤醒状态下，且数据为noice的情况下进入
                if (talk_flag ++ > 80) {    
                    printf("\n\n>>>>talk stop.\n\n");
                    talk_flag = 0;
                }
            } else {
                talk_flag = 1;
                if (rb_bytes_available(__rb_data) >= (afe_chunksize * 1 * sizeof(int16_t))) {
                    rb_write(__rb_data, (char *)res->data, afe_chunksize * 1 * sizeof(int16_t), 10/portTICK_PERIOD_MS);
                } else {
                     printf("ERROR! rb_debug[1] slow!!!\n");
                }
            }
        }      
        //printf("vad state: %s\n", res->vad_state==VAD_SILENCE ? "noise" : "speech");
    }
    vTaskDelete(NULL);
}

#define AUDIO_SAMPLE_RATE 16000
#define AUDIO_CHANNEL_BITS 16

void afe_init(joyinside_event_cb_t wake_up_process, void *wakeup_params)
{
    ESP_ERROR_CHECK(esp_board_init(AUDIO_SAMPLE_RATE, 1, AUDIO_CHANNEL_BITS));
    // ESP_ERROR_CHECK(esp_sdcard_init("/sdcard", 10));
    #define CACHE_SEC 4
    __rb_data = rb_create(CACHE_SEC * AUDIO_SAMPLE_RATE * (AUDIO_CHANNEL_BITS/8), 1);   // 4s ringbuf
    if (!__rb_data) {
        printf(">>Create auido ringbuf error.\n");
    }

    srmodel_list_t *models = esp_srmodel_init("model");
    if (models) {
        for (int i=0; i<models->num; i++) {
            if (strstr(models->model_name[i], ESP_WN_PREFIX) != NULL) {
                printf("wakenet model in flash: %s\n", models->model_name[i]);
            }
        }
    }

    afe_config_t *afe_config = afe_config_init(esp_get_input_format(), models, AFE_TYPE_SR, AFE_MODE_LOW_COST);
    afe_config->vad_init = true;           // 是否在AFE流水线中初始化VAD，默认启用
    afe_config->vad_min_noise_ms = 1000;  // 噪声/静音段的最短持续时间（毫秒）
    afe_config->vad_min_speech_ms = 128;  // 语音段的最短持续时间（毫秒）
    afe_config->vad_delay_ms = 128;       // VAD首帧触发到语音首帧数据的延迟量
    afe_config->vad_mode = VAD_MODE_1;    // 模式值越大，语音触发概率越高
    // print/modify wake word model. 
    if (afe_config->wakenet_model_name) {
        printf("wakeword model in AFE config: %s\n", afe_config->wakenet_model_name);
    }
    if (afe_config->wakenet_model_name_2) {
        printf("wakeword model in AFE config: %s\n", afe_config->wakenet_model_name_2);
    }

    afe_handle = esp_afe_handle_from_config(afe_config);
    esp_afe_sr_data_t *afe_data = afe_handle->create_from_config(afe_config);
    //afe_handle->destroy(afe_data);
 
    afe_config_free(afe_config);
    
    task_flag = 1;
    xTaskCreatePinnedToCore(&feed_Task, "feed", 3 * 1024, (void*)afe_data, 10, NULL, 0);
    xTaskCreatePinnedToCore(&detect_Task, "detect", 3 * 1024, (void*)afe_data, 10, NULL, 1);
    joyinside_event_register(JOYINSIDE_WAKEUP_EVENT, wake_up_process, wakeup_params);
}

void afe_audio_reset()
{
    rb_reset(__rb_data);
}

int get_afe_auido(char *buf, int len, int timeout_ms)
{
    return rb_read(__rb_data, buf, len, timeout_ms/portTICK_PERIOD_MS);
}

void afe_finish()
{
    task_flag = 0;
}
