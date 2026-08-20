#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "joyinside_log.h"
#include "version.h"
#include "esp_spiffs.h"

#include "app_runtime.h"
#include "app_service.h"
#include "app_system.h"
#include "svc_dev_info.h"
#include "svc_wifi.h"
#include "svc_ble.h"
#include "svc_audio.h"
#ifdef CONFIG_NEAR_WAKE_ENABLE_DEFAULT
#include "svc_near_wake.h"
#endif
#include "at_uart_service.h"
#include "ai_cloud.h"
#include "iot_service.h"
#include "svc_monitor.h"

static const char *TAG = "app_main";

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
    /* Log floor: VERBOSE so all levels (V/D/I/W/E) are printed. To silence a
       single module use joyinside_log_set_level_tag(tag, level) instead of
       touching this global floor. */
    joyinside_log_set_level(JOYINSIDE_LOG_LEVEL_VERBOSE);
    /* Mute ESP-IDF's own chatty component logs (nvs/wifi-D/esp_netif/...) so
       only the project's business logs are verbose. See joyinside_log.c. */
    joyinside_log_silence_idf_noise();

    joyinside_log_info(TAG, "+------------------------------------------------+");
    joyinside_log_info(TAG, "|              JOYINSIDE DEVICE                  |");
    joyinside_log_info(TAG, "+------------------------------------------------+");
    joyinside_log_info(TAG, "| Firmware Version : %-27s |", FIRM_VERSION);
    joyinside_log_info(TAG, "| Hardware OEM    : %-27s |", HW_OEM);
    joyinside_log_info(TAG, "| Hardware Version : %-27s |", HW_VERSION);
    joyinside_log_info(TAG, "+------------------------------------------------+");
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
#ifdef CONFIG_NEAR_WAKE_ENABLE_DEFAULT
    app_service_register(svc_near_wake_service());
#endif
    app_service_register(ai_cloud_service());
    app_service_register(iot_service());
    app_service_register(svc_monitor_service());  /* passive diagnostics: register last */

    app_runtime_run();  /* does not return */
}
