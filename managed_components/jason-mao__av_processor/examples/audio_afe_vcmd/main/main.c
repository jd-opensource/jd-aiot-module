/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdio.h>
#include <inttypes.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_spiffs.h"
#include "esp_codec_dev.h"
#include "esp_gmf_afe.h"
#include "esp_gmf_oal_mem.h"
#include "audio_processor.h"
#include "esp_board_manager_adapter.h"

static const char *TAG = "AUDIO_AFE_VCMD";

#define AUDIO_BUFFER_SIZE 1024
#define WAKEUP_PROMPT_URI "file://spiffs/I_comeon_wakeup.wav"
#define SPIFFS_BASE_PATH "/spiffs"
#define SPIFFS_PARTITION_LABEL "spiffs_data"

static audio_recorder_handle_t s_recorder = NULL;
static TaskHandle_t s_recorder_task = NULL;
static audio_play_handle_t s_playback = NULL;
static audio_play_handle_t s_prompt = NULL;
static audio_feeder_handle_t s_feeder = NULL;

static esp_err_t spiffs_init(void)
{
    esp_vfs_spiffs_conf_t conf = {
        .base_path = SPIFFS_BASE_PATH,
        .partition_label = SPIFFS_PARTITION_LABEL,
        .max_files = 4,
        .format_if_mount_failed = false,
    };

    esp_err_t ret = esp_vfs_spiffs_register(&conf);
    if (ret != ESP_OK) {
        if (ret == ESP_FAIL) {
            ESP_LOGE(TAG, "Failed to mount SPIFFS at %s", SPIFFS_BASE_PATH);
        } else if (ret == ESP_ERR_NOT_FOUND) {
            ESP_LOGE(TAG, "SPIFFS partition '%s' not found", SPIFFS_PARTITION_LABEL);
        } else {
            ESP_LOGE(TAG, "Failed to init SPIFFS: %s", esp_err_to_name(ret));
        }
        return ret;
    }

    size_t total = 0;
    size_t used = 0;
    ret = esp_spiffs_info(SPIFFS_PARTITION_LABEL, &total, &used);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to get SPIFFS info: %s", esp_err_to_name(ret));
        return ret;
    }

    ESP_LOGI(TAG, "SPIFFS mounted at %s, total=%u, used=%u",
             SPIFFS_BASE_PATH, (unsigned)total, (unsigned)used);
    return ESP_OK;
}

static esp_err_t board_audio_write_cb(uint8_t *data, int data_size, void *ctx)
{
    esp_codec_dev_handle_t play_dev = (esp_codec_dev_handle_t)ctx;
    return esp_codec_dev_write(play_dev, data, data_size) == ESP_CODEC_DEV_OK ? ESP_OK : ESP_FAIL;
}

static esp_err_t board_audio_read_cb(uint8_t *data, int data_size, void *ctx)
{
    esp_codec_dev_handle_t rec_dev = (esp_codec_dev_handle_t)ctx;
    esp_err_t res = esp_codec_dev_read(rec_dev, data, data_size);
    if (res != ESP_OK) {
        ESP_LOGW(TAG, "Failed to read from codec dev: %s", esp_err_to_name(res));
    }
    return res == ESP_OK ? ESP_OK : ESP_FAIL;
}

static const char *audio_play_state_to_name(audio_play_state_t state)
{
    switch (state) {
        case AUDIO_PLAY_STATE_IDLE:
            return "IDLE";
        case AUDIO_PLAY_STATE_PLAYING:
            return "PLAYING";
        case AUDIO_PLAY_STATE_FINISHED:
            return "FINISHED";
        case AUDIO_PLAY_STATE_STOPPED:
            return "STOPPED";
        case AUDIO_PLAY_STATE_PAUSED:
            return "PAUSED";
        case AUDIO_PLAY_STATE_ERROR:
            return "ERROR";
        default:
            return "UNKNOWN";
    }
}

static void audio_play_event_cb(audio_play_state_t state, void *ctx)
{
    const char *player_name = ctx ? (const char *)ctx : "player";
    ESP_LOGI(TAG, "%s event: %s (%d)", player_name, audio_play_state_to_name(state), state);
}

static void audio_recorder_event_cb(audio_recorder_handle_t recorder, void *event, void *ctx)
{
    (void)recorder;
    (void)ctx;
    esp_gmf_afe_evt_t *afe_event = (esp_gmf_afe_evt_t *)event;

    if (!afe_event) {
        ESP_LOGW(TAG, "Recorder event: NULL event");
        return;
    }

    switch (afe_event->type) {
        case ESP_GMF_AFE_EVT_WAKEUP_START:
            ESP_LOGI(TAG, "AFE event: WAKEUP_START");
            if (s_prompt) {
                esp_err_t ret = audio_playback_play(s_prompt, WAKEUP_PROMPT_URI);
                if (ret != ESP_OK) {
                    ESP_LOGW(TAG, "Failed to play wakeup prompt: %s", esp_err_to_name(ret));
                }
            }
            break;
        case ESP_GMF_AFE_EVT_WAKEUP_END:
            ESP_LOGI(TAG, "AFE event: WAKEUP_END");
            break;
        case ESP_GMF_AFE_EVT_VAD_START:
            ESP_LOGI(TAG, "AFE event: VAD_START");
            break;
        case ESP_GMF_AFE_EVT_VAD_END:
            ESP_LOGI(TAG, "AFE event: VAD_END");
            break;
        case ESP_GMF_AFE_EVT_VCMD_DECT_TIMEOUT:
            ESP_LOGI(TAG, "AFE event: VCMD_TIMEOUT");
            break;
        default:
            if (afe_event->type >= ESP_GMF_AFE_EVT_VCMD_DECTECTED && afe_event->event_data) {
                esp_gmf_afe_vcmd_info_t *info = (esp_gmf_afe_vcmd_info_t *)afe_event->event_data;
                ESP_LOGI(TAG, "AFE event: VCMD_DETECTED command=%d phrase_id=%d prob=%f str=%s",
                         afe_event->type, info->phrase_id, info->prob, info->str);
                break;
            }
            ESP_LOGI(TAG, "AFE event type: %d", afe_event->type);
            break;
    }
}

static void recorder_drain_task(void *arg)
{
    (void)arg;
    uint8_t *audio_data = esp_gmf_oal_calloc(1, AUDIO_BUFFER_SIZE);
    if (!audio_data) {
        ESP_LOGE(TAG, "Failed to allocate audio buffer");
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "Recorder drain task started");
    uint32_t read_count = 0;
    while (1) {
        int ret = audio_recorder_read_data(s_recorder, audio_data, AUDIO_BUFFER_SIZE);
        if (ret > 0) {
            read_count++;
            if ((read_count % 300) == 0) {
                ESP_LOGI(TAG, "recorder read_count=%" PRIu32 " last_bytes=%d", read_count, ret);
            }
        } else if (ret < 0) {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
}

static esp_err_t open_sr_recorder(const av_processor_afe_config_t *afe_config,
                                  const av_processor_encoder_config_t *encoder_cfg)
{
    audio_recorder_config_t recorder_config = DEFAULT_AUDIO_RECORDER_CONFIG();
    esp_err_t ret;

    if (!afe_config || !encoder_cfg) {
        return ESP_ERR_INVALID_ARG;
    }

    recorder_config.encoder_cfg = *encoder_cfg;
    recorder_config.afe_config = *afe_config;
    recorder_config.recorder_event_cb = audio_recorder_event_cb;
    recorder_config.recorder_ctx = NULL;

    ret = audio_recorder_open(&recorder_config, &s_recorder);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to open SR recorder");
        return ret;
    }

    if (xTaskCreate(recorder_drain_task, "rec_drain", 4096, NULL, 5, &s_recorder_task) != pdPASS) {
        ESP_LOGE(TAG, "Failed to create drain task");
        audio_recorder_close(s_recorder);
        s_recorder = NULL;
        return ESP_FAIL;
    }

    return ESP_OK;
}

static esp_err_t audio_afe_vcmd_init(void)
{
    esp_board_manager_adapter_info_t bsp_info = {0};
    esp_board_manager_adapter_config_t bsp_config = ESP_BOARD_MANAGER_ADAPTER_CONFIG_DEFAULT();
    audio_manager_config_t manager_config = DEFAULT_AUDIO_MANAGER_CONFIG();
    audio_play_config_t playback_config = DEFAULT_AUDIO_PLAY_CONFIG();
    audio_play_config_t prompt_config = DEFAULT_AUDIO_PLAY_PROMPT_CONFIG();
    audio_feeder_config_t feeder_config = DEFAULT_AUDIO_FEEDER_CONFIG();
    av_processor_encoder_config_t recorder_encoder_cfg = {0};
    av_processor_decoder_config_t feeder_decoder_cfg = {0};
    av_processor_afe_config_t afe_config = DEFAULT_AV_PROCESSOR_AFE_CONFIG();

    afe_config.mode.afe.afe_type = AFE_TYPE_SR;
    afe_config.mode.afe.algo_mask = AV_PROCESSOR_AFE_FLAG_AEC_ENABLE |
                                    AV_PROCESSOR_AFE_FLAG_AI_MODE_WAKEUP |
                                    AV_PROCESSOR_AFE_FLAG_NS_ENABLE |
                                    AV_PROCESSOR_AFE_FLAG_VAD_ENABLE |
                                    AV_PROCESSOR_AFE_FLAG_AGC_ENABLE |
                                    AV_PROCESSOR_AFE_FLAG_VCMD_DETECT_ENABLE;

    ESP_RETURN_ON_ERROR(esp_board_manager_adapter_init(&bsp_config, &bsp_info), TAG,
                        "Failed to init board manager adapter");

    bsp_info.sample_rate = 16000;
    bsp_info.sample_bits = 16;
    bsp_info.channels = 4;

    manager_config.play_io.write_cb = board_audio_write_cb;
    manager_config.play_io.write_ctx = bsp_info.play_dev;
    manager_config.rec_io.read_cb = board_audio_read_cb;
    manager_config.rec_io.read_ctx = bsp_info.rec_dev;
    strcpy(manager_config.mic_layout, "MRM");
    manager_config.play_io.audio_info.sample_rate = bsp_info.sample_rate;
    manager_config.play_io.audio_info.sample_bits = bsp_info.sample_bits;
    manager_config.play_io.audio_info.channels = bsp_info.channels;
    manager_config.rec_io.audio_info = manager_config.play_io.audio_info;
    ESP_RETURN_ON_ERROR(audio_manager_init(&manager_config), TAG, "Failed to init audio manager");

    {
        esp_codec_dev_sample_info_t fs = {
            .sample_rate = 16000,
            .bits_per_sample = 16,
            .channel = 4,
            .channel_mask = ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0) | ESP_CODEC_DEV_MAKE_CHANNEL_MASK(1) | ESP_CODEC_DEV_MAKE_CHANNEL_MASK(2),
        };
        esp_codec_dev_open(bsp_info.rec_dev, &fs);

        esp_codec_dev_sample_info_t play_fs = {
            .sample_rate = 16000,
            .bits_per_sample = 16,
            .channel = 2,
            .channel_mask = 0x01,
        };
        esp_codec_dev_open(bsp_info.play_dev, &play_fs);
    }

    ESP_RETURN_ON_ERROR(esp_codec_dev_set_out_vol(bsp_info.play_dev, 60), TAG, "Failed to set output volume");
    ESP_RETURN_ON_ERROR(esp_codec_dev_set_in_gain(bsp_info.rec_dev, 26.0), TAG, "Failed to set input gain");

    playback_config.event_cb = audio_play_event_cb;
    playback_config.event_cb_ctx = "playback";
    ESP_RETURN_ON_ERROR(audio_playback_open(&playback_config, &s_playback), TAG, "Failed to open audio playback");

    prompt_config.event_cb = audio_play_event_cb;
    prompt_config.event_cb_ctx = "prompt";
    prompt_config.block_until_done = false;
    ESP_RETURN_ON_ERROR(audio_playback_open(&prompt_config, &s_prompt), TAG, "Failed to open audio prompt");

    recorder_encoder_cfg.format = AV_PROCESSOR_FORMAT_ID_PCM;
    recorder_encoder_cfg.params.pcm.audio_info.sample_rate = 16000;
    recorder_encoder_cfg.params.pcm.audio_info.sample_bits = 16;
    recorder_encoder_cfg.params.pcm.audio_info.channels = 1;
    recorder_encoder_cfg.params.pcm.audio_info.frame_duration = 20;

    ESP_RETURN_ON_ERROR(open_sr_recorder(&afe_config, &recorder_encoder_cfg), TAG, "Failed to open SR recorder");

    feeder_decoder_cfg.format = AV_PROCESSOR_FORMAT_ID_PCM;
    feeder_decoder_cfg.params.pcm.audio_info.sample_rate = 16000;
    feeder_decoder_cfg.params.pcm.audio_info.sample_bits = 16;
    feeder_decoder_cfg.params.pcm.audio_info.channels = 1;
    feeder_decoder_cfg.params.pcm.audio_info.frame_duration = 20;

    feeder_config.decoder_cfg = feeder_decoder_cfg;
    ESP_RETURN_ON_ERROR(audio_feeder_open(&feeder_config, &s_feeder), TAG, "Failed to open audio feeder");
    ESP_RETURN_ON_ERROR(audio_processor_mixer_open(s_playback, s_feeder), TAG, "Failed to open audio mixer");
    ESP_RETURN_ON_ERROR(audio_processor_ramp_control(AUDIO_MIXER_FOCUS_BALANCED), TAG,
                        "Failed to set default mixer focus");
    ESP_RETURN_ON_ERROR(audio_feeder_start(s_feeder), TAG, "Failed to start audio feeder");

    ESP_LOGI(TAG, "audio_afe_vcmd example ready (AFE_TYPE_SR with vcmd detect)");
    return ESP_OK;
}

void app_main(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    ESP_ERROR_CHECK(spiffs_init());

    ESP_ERROR_CHECK(audio_afe_vcmd_init());
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
