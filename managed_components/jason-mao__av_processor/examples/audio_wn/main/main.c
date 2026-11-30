/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>
#include <inttypes.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include "sdkconfig.h"

#include "esp_check.h"
#include "esp_codec_dev.h"
#include "audio_processor.h"

#include "esp_board_manager_includes.h"

static const char *TAG = "AUDIO_WN";

#define AUDIO_BUFFER_SIZE 1024

static esp_err_t board_audio_write_cb(uint8_t *data, int data_size, void *ctx)
{
    esp_codec_dev_handle_t play_dev = (esp_codec_dev_handle_t)ctx;
    return esp_codec_dev_write(play_dev, data, data_size) == ESP_CODEC_DEV_OK ? ESP_OK : ESP_FAIL;
}

static esp_err_t board_audio_read_cb(uint8_t *data, int data_size, void *ctx)
{
    esp_codec_dev_handle_t rec_dev = (esp_codec_dev_handle_t)ctx;
    return esp_codec_dev_read(rec_dev, data, data_size) == ESP_CODEC_DEV_OK ? ESP_OK : ESP_FAIL;
}

static void audio_recorder_event_cb(audio_recorder_handle_t recorder, void *event, void *ctx)
{
    (void)recorder;
    (void)ctx;

    audio_recorder_wn_event_t *wn_event = (audio_recorder_wn_event_t *)event;
    if (!wn_event) {
        ESP_LOGW(TAG, "Recorder event callback received NULL event");
        return;
    }
    ESP_LOGI(TAG, "WakeNet detected, trigger channel: %" PRIi32, wn_event->trigger_ch);
}

static audio_recorder_handle_t s_recorder = NULL;
static audio_play_handle_t s_playback = NULL;
static audio_feeder_handle_t s_feeder = NULL;

static esp_err_t audio_wn_init(void)
{

    esp_err_t ret = ESP_OK;
    dev_audio_codec_handles_t *adc_handle = NULL;
    dev_audio_codec_handles_t *dac_handle = NULL;

    ret = esp_board_manager_init_device_by_name(ESP_BOARD_DEVICE_NAME_AUDIO_DAC);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize audio DAC device");
    }

    ret = esp_board_manager_init_device_by_name(ESP_BOARD_DEVICE_NAME_AUDIO_ADC);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize audio ADC device");
    }

    ret = esp_board_manager_get_device_handle(ESP_BOARD_DEVICE_NAME_AUDIO_DAC, (void **)&dac_handle);
    if (ret != ESP_OK || dac_handle == NULL) {
        ESP_LOGE(TAG, "Failed to get DAC device handle");
    }

    ret = esp_board_manager_get_device_handle(ESP_BOARD_DEVICE_NAME_AUDIO_ADC, (void **)&adc_handle);
    if (ret != ESP_OK || adc_handle == NULL) {
        ESP_LOGE(TAG, "Failed to get ADC device handle");
    }

    esp_codec_dev_sample_info_t fs = {
        .sample_rate = 16000,
        .channel = 1,
        .bits_per_sample = 16,
    };

    ret = esp_codec_dev_open(dac_handle->codec_dev, &fs);
    if (ret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "Failed to open DAC codec device");
    }

    ret = esp_codec_dev_open(adc_handle->codec_dev, &fs);
    if (ret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "Failed to open ADC codec device");
        goto cleanup;
    }



    esp_spot_codec_board_handle_t board = {0};
    av_processor_afe_config_t custom_config = DEFAULT_AV_PROCESSOR_CUSTOM_CONFIG();
    /* Current custom frontend example: enable standalone WakeNet only. */
    custom_config.mode.custom.algo_mask = AV_PROCESSOR_CUSTOM_FLAG_WAKENET_ENABLE;
    audio_manager_config_t config = DEFAULT_AUDIO_MANAGER_CONFIG();

    config.play_io.write_cb = board_audio_write_cb;
    config.play_io.write_ctx = dac_handle->codec_dev;
    config.rec_io.read_cb = board_audio_read_cb;
    config.rec_io.read_ctx = adc_handle->codec_dev;
    strcpy(config.mic_layout, "M");
    audio_manager_config_set_same_io_format(&config, 16000, 16, 1);
    audio_manager_init(&config);

    esp_codec_dev_set_out_vol(dac_handle->codec_dev, 60);
    esp_codec_dev_set_in_gain(adc_handle->codec_dev, 26.0);

    audio_play_config_t playback_config = DEFAULT_AUDIO_PLAY_CONFIG();
    audio_playback_open(&playback_config, &s_playback);

    av_processor_encoder_config_t recorder_cfg = {0};
    recorder_cfg.format = AV_PROCESSOR_FORMAT_ID_G711A;
    recorder_cfg.params.g711.audio_info.sample_rate = 16000;
    recorder_cfg.params.g711.audio_info.sample_bits = 16;
    recorder_cfg.params.g711.audio_info.channels = 1;
    recorder_cfg.params.g711.audio_info.frame_duration = 20;

    audio_recorder_config_t recorder_config = DEFAULT_AUDIO_RECORDER_CONFIG();
    memcpy((void *)&recorder_config.encoder_cfg, &recorder_cfg, sizeof(av_processor_encoder_config_t));
    memcpy(&recorder_config.afe_config, &custom_config, sizeof(av_processor_afe_config_t));
    recorder_config.recorder_event_cb = audio_recorder_event_cb;
    recorder_config.recorder_ctx = NULL;
    audio_recorder_open(&recorder_config, &s_recorder);

    av_processor_decoder_config_t feeder_cfg = {0};
    feeder_cfg.format = AV_PROCESSOR_FORMAT_ID_G711A;
    feeder_cfg.params.g711.audio_info.sample_rate = 16000;
    feeder_cfg.params.g711.audio_info.sample_bits = 16;
    feeder_cfg.params.g711.audio_info.channels = 1;
    feeder_cfg.params.g711.audio_info.frame_duration = 20;

    audio_feeder_config_t feeder_config = DEFAULT_AUDIO_FEEDER_CONFIG();
    memcpy((void *)&feeder_config.decoder_cfg, &feeder_cfg, sizeof(av_processor_decoder_config_t));
    audio_feeder_open(&feeder_config, &s_feeder);
    audio_feeder_start(s_feeder);

    return ESP_OK;
}

int app_main(void)
{
    if (audio_wn_init() != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize audio WakeNet example");
        return ESP_FAIL;
    }

    uint8_t *audio_data = esp_gmf_oal_calloc(1, AUDIO_BUFFER_SIZE);
    if (!audio_data) {
        ESP_LOGE(TAG, "Failed to allocate audio buffer");
        return ESP_FAIL;
    }
    while (1) {
        static int count = 0;
        int ret = audio_recorder_read_data(s_recorder, audio_data, AUDIO_BUFFER_SIZE);
        if (ret > 0 && count++ % 20 == 0) {
            ESP_LOGI(TAG, "Read %d bytes of audio data", ret);
            ESP_GMF_MEM_SHOW(TAG);
        }
    }
    return 0;
}
