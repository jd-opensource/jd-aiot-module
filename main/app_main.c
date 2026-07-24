#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"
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
        ESP_LOGE(TAG, "Power on failed: gpio_config returned %s", esp_err_to_name(ret));
        return ret;
    }
    gpio_set_level(BOARD_DCDC_5V_EN_PIN, 1);
    return ESP_OK;
}

void app_main(void)
{
    ESP_ERROR_CHECK(board_power_on());
    ESP_LOGI(TAG, "Boot 'joyinside': starting runtime");

    ESP_ERROR_CHECK(app_runtime_init());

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
