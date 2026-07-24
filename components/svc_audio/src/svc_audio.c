#include "svc_audio.h"
#include "app_event.h"

#include "esp_log.h"

#include "drv_us673.h"
#include "svc_dev_info.h"

static const char *TAG = "svc_audio";

#define AUDIO_VOLUME_DEFAULT  80
#define AUDIO_VOLUME_MAX      100

static void on_us673_wake(void *ctx)
{
    (void)ctx;
    /* Runs on the driver RX task; post is non-blocking. */
    app_event_post(APP_EVT_WAKEUP);
}

static void on_us673_reply_finished(void *ctx)
{
    (void)ctx;
    /* Runs on the driver RX/drain context; post is non-blocking. */
    app_event_post(APP_EVT_AI_REPLY_FINISHED);
}

static void on_wifi_connect_start(int event_id, void *ctx)
{
    (void)event_id;
    (void)ctx;
    drv_us673_play_prompt("file://v/d/wifi_connecting.mp3");
}

static void on_volume_changed(int event_id, void *ctx)
{
    (void)event_id;
    (void)ctx;
    int vol = AUDIO_VOLUME_DEFAULT;
    dev_info_get(KV_DEV_VOL, (char *)&vol, sizeof(vol));
    if (vol < 0) {
        vol = 0;
    } else if (vol > AUDIO_VOLUME_MAX) {
        vol = AUDIO_VOLUME_MAX;
    }
    drv_us673_set_volume((uint8_t)vol);
}

static esp_err_t svc_audio_init(void *ctx)
{
    (void)ctx;
    drv_us673_config_t cfg = {
        .on_wake = on_us673_wake,
        .on_reply_finished = on_us673_reply_finished,
    };
    esp_err_t err = drv_us673_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Init failed: drv_us673_init returned %s", esp_err_to_name(err));
        return err;
    }
    app_event_subscribe(APP_EVT_WIFI_CONNECT_START, on_wifi_connect_start, NULL);
    app_event_subscribe(APP_EVT_VOLUME_CHANGED, on_volume_changed, NULL);
    ESP_LOGI(TAG, "Init 'svc_audio': US673 up, prompt path ready");
    return ESP_OK;
}

static esp_err_t svc_audio_deinit(void *ctx)
{
    (void)ctx;
    drv_us673_deinit();
    return ESP_OK;
}

static const app_service_t s_service = {
    .name = "svc_audio",
    .init = svc_audio_init,
    .start = NULL,
    .stop = NULL,
    .deinit = svc_audio_deinit,
    .ctx = NULL,
};

const app_service_t *svc_audio_service(void)
{
    return &s_service;
}
