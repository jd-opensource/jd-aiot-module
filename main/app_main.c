#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "joyinside_log.h"
#include "esp_spiffs.h"
#include "driver/gpio.h"

#include "app_runtime.h"
#include "app_service.h"
#include "app_system.h"
#include "svc_dev_info.h"
#include "svc_wifi.h"
#include "svc_ble.h"
#include "svc_audio.h"
#include "svc_at_uart.h"
#include "svc_ai_cloud.h"
#include "svc_iot_cloud.h"

/* Board 5V DCDC enable (IO8, active high): powers SPK / MIC / US673 downstream.
   Must be asserted before any audio path is used. */
#define BOARD_DCDC_5V_EN_PIN  GPIO_NUM_8

static const char *TAG = "app_main";

static esp_err_t board_power_on(void)
{
    gpio_config_t io_conf = {
        .pin_bit_mask = 1ULL << BOARD_DCDC_5V_EN_PIN,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t ret = gpio_config(&io_conf);
    if (ret != ESP_OK) {
        joyinside_log_err(TAG, "Power on failed: gpio_config returned %s", esp_err_to_name(ret));
        return ret;
    }
    gpio_set_level(BOARD_DCDC_5V_EN_PIN, 1);
    return ESP_OK;
}

/* Mount the data SPIFFS partitions used by the app: "voice" (read-only prompt
   image at /v, consumed by drv_us673 prompt playback) and "mcu" (writable, at
   /mcu, the landing area for downloaded external-host firmware before the XMODEM
   bridge). Mount failures are logged but non-fatal. Ported from the reference
   flash_mount_init(); part of the device's local (pre-service) init layer. */
static void flash_mount_init(void)
{
    esp_vfs_spiffs_conf_t voice_conf = {
        .base_path = "/v",
        .partition_label = "voice",
        .max_files = 5,
        .format_if_mount_failed = false,
    };
    esp_err_t ret = esp_vfs_spiffs_register(&voice_conf);
    if (ret != ESP_OK) {
        joyinside_log_err(TAG, "Failed to mount voice SPIFFS (%s)", esp_err_to_name(ret));
    }

    esp_vfs_spiffs_conf_t mcu_conf = {
        .base_path = "/mcu",
        .partition_label = "mcu",
        .max_files = 3,
        .format_if_mount_failed = true,
    };
    ret = esp_vfs_spiffs_register(&mcu_conf);
    if (ret != ESP_OK) {
        joyinside_log_err(TAG, "Failed to mount mcu SPIFFS (%s)", esp_err_to_name(ret));
        return;
    }

    size_t total = 0, used = 0;
    if (esp_spiffs_info(voice_conf.partition_label, &total, &used) == ESP_OK) {
        joyinside_log_info(TAG, "Partition %s: total=%d used=%d free=%d",
                 voice_conf.partition_label, (int)total, (int)used, (int)(total - used));
    }
    if (esp_spiffs_info(mcu_conf.partition_label, &total, &used) == ESP_OK) {
        joyinside_log_info(TAG, "Partition %s: total=%d used=%d free=%d",
                 mcu_conf.partition_label, (int)total, (int)used, (int)(total - used));
    }
}

void app_main(void)
{
    /* 日志级别: INFO 起(V/D 仍关)。之前收尾阶段临时压到 ERROR 曾导致 cias_log_frame 等
       INFO 日志被过滤看不到, 现恢复。要静默某一路可用 joyinside_log_set_level_tag(tag, level)
       只压该 TAG, 无需再动这里。 */
    joyinside_log_set_level(JOYINSIDE_LOG_LEVEL_INFO);

    ESP_ERROR_CHECK(board_power_on());
    joyinside_log_info(TAG, "Boot 'joyinside': starting runtime");

    ESP_ERROR_CHECK(app_runtime_init());

    /* Local init: mount the data filesystems before services start (prompt
       playback and OTA download both need them). */
    flash_mount_init();

    /* Service wiring: the app decides which services exist. Registration
       order is init/start order. */
    app_service_register(app_system_service());
    app_service_register(svc_dev_info_service());
    app_service_register(svc_wifi_service());
    app_service_register(svc_ble_service());
    app_service_register(svc_at_uart_service());
    app_service_register(svc_audio_service());
    app_service_register(svc_ai_cloud_service());
    app_service_register(svc_iot_cloud_service());

    app_runtime_run();  /* does not return */
}
