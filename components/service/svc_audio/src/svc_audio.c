#include "svc_audio.h"

#include <string.h>

#include "app_event.h"

#include "joyinside_log.h"

#include "drv_us673.h"
#include "drv_at_uart.h"
#include "at_uart_service.h"
#include "svc_dev_info.h"

static const char *TAG = "svc_audio";

#define SVC_AUDIO_DEFAULT_MIC_GAIN 10
#define SVC_AUDIO_DEFAULT_AEC_GAIN 10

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

/* Build-time dialogue mode: CONFIG_DIALOGUE_MULITI -> multi-turn (full-duplex),
   otherwise single-turn (half-duplex). drv_us673_init seeds this into the
   driver's SoT; the factory 0x0F08 command overrides it at runtime. This closes
   the refactor regression where the unregistered callback defaulted to true
   (multi-turn) even on a CONFIG_DIALOGUE_SINGLE build. */
static bool on_multi_dialogue(void *ctx)
{
    (void)ctx;
#ifdef CONFIG_DIALOGUE_MULITI
    return true;
#else
    return false;
#endif
}

static void on_volume_changed(const app_event_t *evt, void *ctx)
{
    (void)ctx;
    int vol = 0;
    const void *payload = app_event_payload(evt);
    if (evt->len != sizeof(vol) || payload == NULL) {
        joyinside_log_warn(TAG, "Volume changed: missing payload");
        return;
    }
    memcpy(&vol, payload, sizeof(vol));
    if (vol < 0) {
        vol = 0;
    } else if (vol > AUDIO_VOLUME_MAX) {
        vol = AUDIO_VOLUME_MAX;
    }
    drv_us673_set_volume((uint8_t)vol);
}

/* ── Factory ops (registered with svc_at_uart; run on the AT RX task) ─────── */

static int factory_audio_op(int mode, void *ctx)
{
    (void)ctx;
    drv_us673_factory_audio(mode);
    return 0;
}

static int play_prompt_op(const char *uri, void *ctx)
{
    (void)ctx;
    return drv_us673_play_prompt(uri) ? 0 : 1;
}

static void us673_passthrough_op(void *ctx)
{
    (void)ctx;
    drv_us673_bridge_enter();
}

static void set_dialogue_mode_op(int mode, void *ctx)
{
    (void)ctx;
    /* Factory 0x0F08: toggle single/multi-turn at runtime. mode 0=single(half),
       1=multi(full). drv_us673_set_multi_dialogue is the sole SoT mutator. */
    drv_us673_set_multi_dialogue(mode != 0);
}

static esp_err_t svc_audio_init(void *ctx)
{
    (void)ctx;
    drv_us673_config_t cfg = {
        .on_wake = on_us673_wake,
        .on_reply_finished = on_us673_reply_finished,
        .multi_dialogue = on_multi_dialogue,
    };
    esp_err_t err = drv_us673_init(&cfg);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "Init failed: drv_us673_init returned %s", esp_err_to_name(err));
        return err;
    }
    /* US673 就绪后下发默认 MIC/AEC 模拟增益。
     * mic 未 open 时缓存,下次 byle_mic_open 自动应用。 */
    drv_us673_set_mic_aec_gain(SVC_AUDIO_DEFAULT_MIC_GAIN, SVC_AUDIO_DEFAULT_AEC_GAIN);
    app_event_subscribe(APP_EVT_VOLUME_CHANGED, on_volume_changed, NULL);

    /* Factory (0x0Fxx) US673 actions arrive on the AT UART (svc_at_uart) but
       drive the US673 we own — register the DI ops seam. */
    static const svc_at_uart_factory_ops_t factory_ops = {
        .factory_audio = factory_audio_op,
        .play_prompt = play_prompt_op,
        .us673_passthrough = us673_passthrough_op,
        .set_dialogue_mode = set_dialogue_mode_op,
    };
    svc_at_uart_set_factory_ops(&factory_ops, NULL);

    /* US673 LOTA bridge: wire the two drivers' raw byte pipe (each depends only
       on app_core; this audio-domain service does the cross-driver wiring). */
    drv_at_uart_set_raw_passthrough(drv_us673_bridge_active, drv_us673_bridge_forward);
    drv_us673_set_bridge_host_sink(drv_at_uart_usj_write_raw);

    joyinside_log_info(TAG, "Init 'svc_audio': US673 up, prompt path ready");
    return ESP_OK;
}

static esp_err_t svc_audio_start(void *ctx)
{
    (void)ctx;
    /* Re-apply the persisted volume on boot. The KV value is the volume SoT
       (the US673 driver never reads KV, so cias_config_after_ready can't restore
       it), and svc_dev_info write persists it — but nothing pushes it back after
       a restart, so US673 would run at its own default. Posting VOLUME_CHANGED
       replays the normal path: svc_audio -> drv_us673_set_volume (apply) and
       svc_at_uart -> AT_CMD_VOL_CHANGE_NOTIFY (report to the MCU host). Done in
       start (not init) so every subscriber is already subscribed and US673 is
       ready — start_all runs only after all services' init_all completes. */
    int vol = AUDIO_VOLUME_DEFAULT;
    dev_info_get(KV_DEV_VOL, (char *)&vol, sizeof(vol));
    app_event_post_data(APP_EVT_VOLUME_CHANGED, &vol, sizeof(vol));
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
    .start = svc_audio_start,
    .stop = NULL,
    .deinit = svc_audio_deinit,
    .ctx = NULL,
};

const app_service_t *svc_audio_service(void)
{
    return &s_service;
}
