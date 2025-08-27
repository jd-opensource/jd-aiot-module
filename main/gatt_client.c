#include <stdint.h>
#include <string.h>
#include <stdbool.h>
#include <stdio.h>

#include "esp_bt.h"
#include "nvs_flash.h"
#include "esp_bt_device.h"
#include "esp_gap_ble_api.h"
#include "esp_gattc_api.h"
#include "esp_gatt_defs.h"
#include "esp_bt_main.h"
#include "esp_system.h"
#include "esp_gatt_common_api.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/ringbuf.h"

#include "app_events.h"
#include "ima_adpcm_codec.h"
#include "jd_voice.h"

#include "ble_client_common.h"
#include "ble_gatt_client.h"

#include "websocket_client.h"
#include "ring_buf.h"

ima_adpcm_decoder_state_t decoder;
ring_buffer_handle_t ringbuffer;

/* 音频处理任务 */
static void audio_consumer_task(void *pv_parameters)
{
    const size_t process_size = VOICE_GATT_DATA_LEN;
    uint8_t audio_data[process_size];
    int16_t *decoded_pcm = malloc(4000);//5 frame, 800 x 5
    
    if (decoded_pcm == NULL) {
        ESP_LOGE(GATTC_TAG, "Failed to allocate memory for decoded_pcm");
        vTaskDelete(NULL);
        return;
    }
    
    audio_message_t *am = audio_message_get();
    if (!am) {
        ESP_LOGE(GATTC_TAG, "Failed to crate audio message struct.");
        goto exit;
    }
    int frame_index = 0;

    while (1) {
        int read_len = ring_buffer_read(ringbuffer, audio_data);
        if (read_len <= 0) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        if (!websocket_client_is_connected()) {
            continue;
        }

        if ((read_len == VOICE_GATT_END_DATA_LEN) && (strncmp((char *)audio_data, VOICE_GATT_END_DATA, VOICE_GATT_END_DATA_LEN) == 0)) {
            ESP_LOGI(GATTC_TAG, "audio_finish_event_send");
            audio_finish_event_send(am);
            continue;
        }
        
        size_t decoded_samples = 0;
        ima_adpcm_error_t ret = ima_adpcm_decoder_reset(&decoder);
        if (ret != IMA_ADPCM_SUCCESS) {
            ESP_LOGE(GATTC_TAG, "Decoder init failed: %d", ret);
            continue;
        }
        ret = ima_adpcm_decode(&decoder,
                                audio_data,
                                read_len,
                                (uint8_t *)decoded_pcm + frame_index * 800,
                                4000 - (frame_index * 800),
                                &decoded_samples);
        if (ret == IMA_ADPCM_SUCCESS) {
            frame_index ++;
            if (frame_index >= 1) {
                if (audio_message_send(am, (uint8_t *)decoded_pcm, frame_index * 800) < 0) {
                    ESP_LOGE(GATTC_TAG, "Failed to send the voice(index: %d)", frame_index);
                }
                frame_index = 0;
            }
        }
    }
exit:
    if (decoded_pcm) {
        free(decoded_pcm);
        decoded_pcm = NULL;
    }
    if (am) {
        free(am);
        am = NULL;
    }
    vTaskDelete(NULL);
}

/* BLE初始化函数 */
int ble_gatt_init(void)
{
    esp_err_t ret;
    
    // 初始化蓝牙控制器
    esp_bt_controller_config_t bt_cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    if ((ret = esp_bt_controller_init(&bt_cfg)) != ESP_OK) {
        ESP_LOGE(GATTC_TAG, "Init controller failed: %s", esp_err_to_name(ret));
        return -1;
    }

    // 启用BLE模式
    if ((ret = esp_bt_controller_enable(ESP_BT_MODE_BLE)) != ESP_OK) {
        ESP_LOGE(GATTC_TAG, "Enable controller failed: %s", esp_err_to_name(ret));
        return -2;
    }

    // 初始化Bluedroid
    if ((ret = esp_bluedroid_init()) != ESP_OK) {
        ESP_LOGE(GATTC_TAG, "Init bluedroid failed: %s", esp_err_to_name(ret));
        return -3;
    }

    // 启用Bluedroid
    if ((ret = esp_bluedroid_enable()) != ESP_OK) {
        ESP_LOGE(GATTC_TAG, "Enable bluedroid failed: %s", esp_err_to_name(ret));
        return -4;
    }
    return ESP_OK;
}

/* BLE任务启动函数 */
void ble_gatt_task(void)
{
    // 初始化解码器
    ima_adpcm_error_t adpcm_err = ima_adpcm_decoder_init(&decoder);
    if (adpcm_err != IMA_ADPCM_SUCCESS) {
        ESP_LOGE(GATTC_TAG, "Decoder init failed: %d", adpcm_err);
        return;
    }

    // 创建环形缓冲区
    ringbuffer = ring_buffer_init(40);
    if (ringbuffer == NULL) {
        ESP_LOGE(GATTC_TAG, "Failed to create ring buffer");
        return;
    }

    ble_client_appRegister();

    // 创建音频处理任务
    xTaskCreate(audio_consumer_task, "audio_consumer", 4096, NULL, 5, NULL);
}
