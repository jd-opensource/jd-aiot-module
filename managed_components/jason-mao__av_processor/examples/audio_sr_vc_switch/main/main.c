/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdio.h>
#include <inttypes.h>
#include <string.h>

#include "nvs_flash.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_check.h"
#include "esp_codec_dev.h"
#include "esp_console.h"
#include "esp_gmf_afe.h"
#include "esp_gmf_oal_mem.h"
#include "esp_log.h"

#include "audio_processor.h"
#include "esp_board_manager_adapter.h"

static const char *TAG = "SR_VC_SWITCH";

#define AUDIO_BUFFER_SIZE      1024
#define RECORDER_LOG_INTERVAL  300
#define CONSOLE_PROMPT         "sr_vc>"

typedef enum {
    RECORDER_ROUTE_SR = 0,
    RECORDER_ROUTE_VC,
    RECORDER_ROUTE_MAX,
} recorder_route_t;

typedef struct {
    const char               *name;
    audio_recorder_handle_t   handle;
    TaskHandle_t              task;
    bool                      paused;
    bool                      wakeup_enabled;
    afe_type_t                afe_type;
} recorder_slot_t;

static recorder_slot_t s_recorders[RECORDER_ROUTE_MAX] = {
    [RECORDER_ROUTE_SR] = {
        .name = "sr",
        .handle = NULL,
        .task = NULL,
        .paused = true,
        .wakeup_enabled = true,
        .afe_type = AFE_TYPE_SR,
    },
    [RECORDER_ROUTE_VC] = {
        .name = "vc",
        .handle = NULL,
        .task = NULL,
        .paused = true,
        .wakeup_enabled = false,
        .afe_type = AFE_TYPE_VC,
    },
};

static esp_err_t board_audio_write_cb(uint8_t *data, int data_size, void *ctx)
{
    esp_codec_dev_handle_t play_dev = (esp_codec_dev_handle_t)ctx;
    return esp_codec_dev_write(play_dev, data, data_size) == ESP_CODEC_DEV_OK ? ESP_OK : ESP_FAIL;
}

static esp_err_t board_audio_read_cb(uint8_t *data, int data_size, void *ctx)
{
    esp_codec_dev_handle_t rec_dev = (esp_codec_dev_handle_t)ctx;
    esp_err_t ret = esp_codec_dev_read(rec_dev, data, data_size);

    return ret == ESP_OK ? ESP_OK : ESP_FAIL;
}

static const char *recorder_run_state_to_name(const recorder_slot_t *slot)
{
    if (!slot || !slot->handle) {
        return "UNAVAILABLE";
    }
    return slot->paused ? "PAUSED" : "RUNNING";
}

static void log_recorder_status(void)
{
    int i = 0;

    for (i = 0; i < RECORDER_ROUTE_MAX; i++) {
        recorder_slot_t *slot = &s_recorders[i];
        ESP_LOGI(TAG, "Recorder %s: %s, afe_type=%s, wakeup=%s, handle=%p",
                 slot->name,
                 recorder_run_state_to_name(slot),
                 slot->afe_type == AFE_TYPE_VC ? "VC" : "SR",
                 slot->wakeup_enabled ? "on" : "off",
                 slot->handle);
    }
}

static recorder_slot_t *find_recorder_slot_by_name(const char *name)
{
    int i = 0;

    if (!name) {
        return NULL;
    }
    for (i = 0; i < RECORDER_ROUTE_MAX; i++) {
        if (strcmp(name, s_recorders[i].name) == 0) {
            return &s_recorders[i];
        }
    }
    return NULL;
}

static recorder_slot_t *find_recorder_slot_by_handle(audio_recorder_handle_t handle)
{
    int i = 0;

    for (i = 0; i < RECORDER_ROUTE_MAX; i++) {
        if (s_recorders[i].handle == handle) {
            return &s_recorders[i];
        }
    }
    return NULL;
}

static esp_err_t recorder_pause_slot(recorder_slot_t *slot)
{
    esp_err_t ret = ESP_OK;

    if (!slot || !slot->handle) {
        return ESP_ERR_INVALID_ARG;
    }
    if (slot->paused) {
        return ESP_OK;
    }

    ret = audio_recorder_pause(slot->handle);
    if (ret == ESP_OK) {
        slot->paused = true;
        ESP_LOGI(TAG, "Recorder %s paused", slot->name);
    }
    return ret;
}

static esp_err_t recorder_resume_slot(recorder_slot_t *slot)
{
    esp_err_t ret = ESP_OK;

    if (!slot || !slot->handle) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!slot->paused) {
        return ESP_OK;
    }

    ret = audio_recorder_resume(slot->handle);
    if (ret == ESP_OK) {
        slot->paused = false;
        ESP_LOGI(TAG, "Recorder %s resumed", slot->name);
    }
    return ret;
}

static esp_err_t recorder_activate_slot(recorder_slot_t *slot)
{
    int i = 0;
    esp_err_t ret = ESP_OK;

    if (!slot || !slot->handle) {
        return ESP_ERR_INVALID_ARG;
    }

    for (i = 0; i < RECORDER_ROUTE_MAX; i++) {
        if (&s_recorders[i] == slot) {
            continue;
        }
        ret = recorder_pause_slot(&s_recorders[i]);
        if (ret != ESP_OK) {
            return ret;
        }
    }
    return recorder_resume_slot(slot);
}

static esp_err_t recorder_pause_all(void)
{
    int i = 0;
    esp_err_t ret = ESP_OK;

    for (i = 0; i < RECORDER_ROUTE_MAX; i++) {
        ret = recorder_pause_slot(&s_recorders[i]);
        if (ret != ESP_OK) {
            return ret;
        }
    }
    return ESP_OK;
}

static void audio_recorder_event_cb(audio_recorder_handle_t recorder, void *event, void *ctx)
{
    recorder_slot_t *slot = (recorder_slot_t *)ctx;
    esp_gmf_afe_evt_t *afe_event = (esp_gmf_afe_evt_t *)event;

    if (!slot) {
        slot = find_recorder_slot_by_handle(recorder);
    }
    if (!slot || !afe_event) {
        return;
    }

    switch (afe_event->type) {
        case ESP_GMF_AFE_EVT_WAKEUP_START:
            ESP_LOGI(TAG, "[%s] WAKEUP_START", slot->name);
            break;
        case ESP_GMF_AFE_EVT_WAKEUP_END:
            ESP_LOGI(TAG, "[%s] WAKEUP_END", slot->name);
            break;
        case ESP_GMF_AFE_EVT_VAD_START:
            ESP_LOGI(TAG, "[%s] VAD_START", slot->name);
            break;
        case ESP_GMF_AFE_EVT_VAD_END:
            ESP_LOGI(TAG, "[%s] VAD_END", slot->name);
            break;
        default:
            break;
    }
}

static void recorder_drain_task(void *arg)
{
    recorder_slot_t *slot = (recorder_slot_t *)arg;
    uint8_t *audio_data = NULL;
    uint32_t read_count = 0;

    if (!slot || !slot->handle) {
        vTaskDelete(NULL);
        return;
    }

    audio_data = esp_gmf_oal_calloc(1, AUDIO_BUFFER_SIZE);
    if (!audio_data) {
        ESP_LOGE(TAG, "Failed to allocate drain buffer for %s", slot->name);
        vTaskDelete(NULL);
        return;
    }

    while (1) {
        int ret = audio_recorder_read_data(slot->handle, audio_data, AUDIO_BUFFER_SIZE);
        if (ret > 0) {
            read_count++;
            if ((read_count % RECORDER_LOG_INTERVAL) == 0) {
                ESP_LOGI(TAG, "[%s] handle=%p read_count=%" PRIu32 " bytes=%d",
                         slot->name, slot->handle, read_count, ret);
            }
        } else {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
}

static esp_err_t open_recorder_slot(recorder_slot_t *slot, const av_processor_afe_config_t *afe_config,
                                    const av_processor_encoder_config_t *encoder_cfg)
{
    audio_recorder_config_t recorder_config = DEFAULT_AUDIO_RECORDER_CONFIG();
    BaseType_t task_ret = pdPASS;
    esp_err_t ret = ESP_OK;

    if (!slot || !afe_config || !encoder_cfg) {
        return ESP_ERR_INVALID_ARG;
    }

    recorder_config.encoder_cfg = *encoder_cfg;
    recorder_config.afe_config = *afe_config;
    recorder_config.recorder_event_cb = audio_recorder_event_cb;
    recorder_config.recorder_ctx = slot;

    ret = audio_recorder_open(&recorder_config, &slot->handle);
    if (ret != ESP_OK) {
        return ret;
    }

    task_ret = xTaskCreate(recorder_drain_task, slot->name, 4096, slot, 5, &slot->task);
    if (task_ret != pdPASS) {
        audio_recorder_close(slot->handle);
        slot->handle = NULL;
        slot->task = NULL;
        return ESP_FAIL;
    }

    slot->paused = false;
    return ESP_OK;
}

static int rec_console_cmd(int argc, char **argv)
{
    recorder_slot_t *slot = NULL;
    esp_err_t ret = ESP_OK;

    if (argc < 2) {
        ESP_LOGI(TAG, "Usage: rec <sr|vc|pause|status>");
        return 0;
    }

    if (strcmp(argv[1], "status") == 0) {
        log_recorder_status();
        return 0;
    }
    if (strcmp(argv[1], "pause") == 0) {
        ret = recorder_pause_all();
    } else {
        slot = find_recorder_slot_by_name(argv[1]);
        if (!slot) {
            ESP_LOGI(TAG, "Unknown route %s, use sr, vc, pause or status", argv[1]);
            return 0;
        }
        ret = recorder_activate_slot(slot);
    }

    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "rec command failed: %s", esp_err_to_name(ret));
        return 1;
    }

    log_recorder_status();
    return 0;
}

static esp_err_t console_init(void)
{
    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t repl_config = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    const esp_console_cmd_t rec_cmd = {
        .command = "rec",
        .help = "rec <sr|vc|pause|status>",
        .hint = NULL,
        .func = rec_console_cmd,
        .argtable = NULL,
    };

    repl_config.prompt = CONSOLE_PROMPT;

#if CONFIG_ESP_CONSOLE_UART
    {
        esp_console_dev_uart_config_t uart_config = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
        ESP_RETURN_ON_ERROR(esp_console_new_repl_uart(&uart_config, &repl_config, &repl), TAG,
                            "Failed to create UART console");
    }
#elif CONFIG_ESP_CONSOLE_USB_CDC
    {
        esp_console_dev_usb_cdc_config_t cdc_config = ESP_CONSOLE_DEV_CDC_CONFIG_DEFAULT();
        ESP_RETURN_ON_ERROR(esp_console_new_repl_usb_cdc(&cdc_config, &repl_config, &repl), TAG,
                            "Failed to create USB CDC console");
    }
#elif CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    {
        esp_console_dev_usb_serial_jtag_config_t usbjtag_config = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
        ESP_RETURN_ON_ERROR(esp_console_new_repl_usb_serial_jtag(&usbjtag_config, &repl_config, &repl), TAG,
                            "Failed to create USB Serial JTAG console");
    }
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif

    ESP_RETURN_ON_ERROR(esp_console_register_help_command(), TAG, "Failed to register help command");
    ESP_RETURN_ON_ERROR(esp_console_cmd_register(&rec_cmd), TAG, "Failed to register rec command");
    ESP_RETURN_ON_ERROR(esp_console_start_repl(repl), TAG, "Failed to start REPL");
    return ESP_OK;
}

static esp_err_t app_audio_init(void)
{
    esp_board_manager_adapter_info_t bsp_info = {0};
    esp_board_manager_adapter_config_t bsp_config = ESP_BOARD_MANAGER_ADAPTER_CONFIG_DEFAULT();
    audio_manager_config_t manager_config = DEFAULT_AUDIO_MANAGER_CONFIG();
    av_processor_encoder_config_t recorder_encoder_cfg = {0};
    av_processor_afe_config_t sr_afe_config = DEFAULT_AV_PROCESSOR_AFE_CONFIG();
    av_processor_afe_config_t vc_afe_config = DEFAULT_AV_PROCESSOR_AFE_CONFIG();

    ESP_RETURN_ON_ERROR(esp_board_manager_adapter_init(&bsp_config, &bsp_info), TAG,
                        "Failed to init board manager adapter");

    manager_config.play_io.write_cb = board_audio_write_cb;
    manager_config.play_io.write_ctx = bsp_info.play_dev;
    manager_config.rec_io.read_cb = board_audio_read_cb;
    manager_config.rec_io.read_ctx = bsp_info.rec_dev;
    strcpy(manager_config.mic_layout, bsp_info.mic_layout);
    audio_manager_config_set_same_io_format(&manager_config, bsp_info.sample_rate,
                                            bsp_info.sample_bits, bsp_info.channels);
    ESP_RETURN_ON_ERROR(audio_manager_init(&manager_config), TAG, "Failed to init audio manager");

    {
        esp_codec_dev_sample_info_t fs = {
            .sample_rate = bsp_info.sample_rate,
            .bits_per_sample = bsp_info.sample_bits,
            .channel = bsp_info.channels,
        };
        esp_codec_dev_open(bsp_info.rec_dev, &fs);
        esp_codec_dev_open(bsp_info.play_dev, &fs);
    }

    ESP_RETURN_ON_ERROR(esp_codec_dev_set_out_vol(bsp_info.play_dev, 60), TAG, "Failed to set output volume");
    ESP_RETURN_ON_ERROR(esp_codec_dev_set_in_gain(bsp_info.rec_dev, 26.0), TAG, "Failed to set input gain");

    recorder_encoder_cfg.format = AV_PROCESSOR_FORMAT_ID_PCM;
    recorder_encoder_cfg.params.pcm.audio_info.sample_rate = 16000;
    recorder_encoder_cfg.params.pcm.audio_info.sample_bits = 16;
    recorder_encoder_cfg.params.pcm.audio_info.channels = 1;
    recorder_encoder_cfg.params.pcm.audio_info.frame_duration = 20;

    sr_afe_config.mode.afe.afe_type = AFE_TYPE_SR;
    sr_afe_config.mode.afe.algo_mask = AV_PROCESSOR_AFE_FLAG_AEC_ENABLE |
                                       AV_PROCESSOR_AFE_FLAG_AI_MODE_WAKEUP |
                                       AV_PROCESSOR_AFE_FLAG_NS_ENABLE |
                                       AV_PROCESSOR_AFE_FLAG_VAD_ENABLE |
                                       AV_PROCESSOR_AFE_FLAG_AGC_ENABLE;

    vc_afe_config.mode.afe.afe_type = AFE_TYPE_VC;
    vc_afe_config.mode.afe.algo_mask = AV_PROCESSOR_AFE_FLAG_AEC_ENABLE |
                                       AV_PROCESSOR_AFE_FLAG_NS_ENABLE |
                                       AV_PROCESSOR_AFE_FLAG_VAD_ENABLE |
                                       AV_PROCESSOR_AFE_FLAG_AGC_ENABLE;

    ESP_RETURN_ON_ERROR(open_recorder_slot(&s_recorders[RECORDER_ROUTE_SR], &sr_afe_config, &recorder_encoder_cfg), TAG,
                        "Failed to open SR recorder");
    ESP_RETURN_ON_ERROR(open_recorder_slot(&s_recorders[RECORDER_ROUTE_VC], &vc_afe_config, &recorder_encoder_cfg), TAG,
                        "Failed to open VC recorder");

    ESP_RETURN_ON_ERROR(recorder_pause_slot(&s_recorders[RECORDER_ROUTE_VC]), TAG, "Failed to pause VC recorder");
    ESP_RETURN_ON_ERROR(recorder_activate_slot(&s_recorders[RECORDER_ROUTE_SR]), TAG, "Failed to activate SR recorder");

    log_recorder_status();
    ESP_LOGI(TAG, "Ready. Use: rec sr | rec vc | rec pause | rec status");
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

    ESP_ERROR_CHECK(app_audio_init());
    ESP_ERROR_CHECK(console_init());

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
