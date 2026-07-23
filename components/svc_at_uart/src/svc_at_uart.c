#include "svc_at_uart.h"

#include "esp_log.h"

#include "drv_at_uart.h"
#include "at_commands.h"

static const char *TAG = "svc_at_uart";

static void on_at_command(uint16_t action_id, const uint8_t *payload, uint16_t len, void *ctx)
{
    (void)ctx;
    at_commands_dispatch(action_id, payload, len);
}

static esp_err_t svc_at_uart_init(void *ctx)
{
    (void)ctx;
    drv_at_uart_config_t cfg = {
        .async_cb = on_at_command,
    };
    esp_err_t err = drv_at_uart_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Init failed: drv_at_uart_init returned %s", esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "Init 'svc_at_uart': control-plane UART up");
    return ESP_OK;
}

static const app_service_t s_service = {
    .name = "svc_at_uart",
    .init = svc_at_uart_init,
    .start = NULL,
    .stop = NULL,
    .deinit = NULL,
    .ctx = NULL,
};

const app_service_t *svc_at_uart_service(void)
{
    return &s_service;
}
