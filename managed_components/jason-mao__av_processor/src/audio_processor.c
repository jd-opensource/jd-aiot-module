/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <inttypes.h>
#include <limits.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_chip_info.h"

#include "esp_gmf_element.h"
#include "esp_gmf_payload.h"
#include "esp_gmf_pool.h"
#include "esp_gmf_pipeline.h"
#include "esp_gmf_audio_helper.h"
#include "esp_gmf_audio_enc.h"
#include "esp_fourcc.h"
#include "esp_audio_enc_default.h"
#include "esp_gmf_audio_dec.h"
#include "esp_audio_types.h"
#include "esp_audio_dec_default.h"
#include "esp_audio_simple_dec_default.h"
#include "av_pipeline_pool.h"
#include "audio_processor_utils.h"
#include "esp_gmf_fifo.h"
#include "esp_gmf_new_databus.h"

#include "esp_vad.h"
#include "esp_afe_config.h"
#include "esp_gmf_wn.h"
#if CONFIG_AUDIO_HLS_ENABLE
#include "esp_hls_io.h"
#endif  /* CONFIG_AUDIO_HLS_ENABLE */
#if CONFIG_AUDIO_AFE_ENABLE && (CONFIG_IDF_TARGET_ESP32 || CONFIG_IDF_TARGET_ESP32S3 || CONFIG_IDF_TARGET_ESP32P4 || CONFIG_IDF_TARGET_ESP32S31)
#include "esp_gmf_afe.h"
#endif  /* CONFIG_AUDIO_AFE_ENABLE */

#include "esp_audio_render.h"
#include "audio_processor.h"

#if CONFIG_AUDIO_PROCESSOR_IMPL_GMF
#include "media_lib_adapter.h"
#endif

#if CONFIG_MEDIA_DUMP_ENABLE
#include "media_dump.h"
#endif  /* CONFIG_MEDIA_DUMP_ENABLE */

#if CONFIG_AUDIO_AFE_ENABLE && (CONFIG_IDF_TARGET_ESP32 || CONFIG_IDF_TARGET_ESP32S3 || CONFIG_IDF_TARGET_ESP32P4 || CONFIG_IDF_TARGET_ESP32S31)
#define AV_PROCESSOR_SUPPORT_AFE 1
#else
#define AV_PROCESSOR_SUPPORT_AFE 0
#endif

#define AUDIO_OPUS_PIP_TASK_STACK_SIZE (4096 * 10)
#define AUDIO_BUFFER_SIZE              (2048)
#define AUDIO_RINGBUFFER_SIZE          (8192)
#define AUDIO_FIFO_NUM                 (5)
#define AUDIO_MANAGER_MAX_PLAYERS      (4)
#define AUDIO_MANAGER_MAX_FEEDERS      (2)
#define AUDIO_RENDER_DRAIN_POLL_MS     (10)
#define AUDIO_RENDER_DRAIN_SETTLE_MS   (20)
#define AUDIO_FEEDER_PIPELINE_DONE_BIT BIT0
#define AUDIO_FEEDER_PIPELINE_ERR_BIT  BIT1
#define AUDIO_DRAIN_WAIT_FOREVER_MS    UINT32_MAX
#define SAFE_CLEANUP(handle, cleanup_fn) \
    do {                                 \
        if ((handle) != NULL) {          \
            cleanup_fn(handle);          \
            (handle) = NULL;             \
        }                                \
    } while (0)

static char *TAG = "AUDIO_PROCESSOR";

enum audio_render_stream_type_e {
    AUDIO_RENDER_STREAM_FEEDER   = 0,
    AUDIO_RENDER_STREAM_PLAYBACK = 1,
    AUDIO_RENDER_STREAM_TYPE_MAX = 2,
};

enum audio_play_state_e {
    AUDIO_RUN_STATE_IDLE,
    AUDIO_RUN_STATE_PLAYING,
    AUDIO_RUN_STATE_CLOSED,
    AUDIO_RUN_STATE_PAUSED,
};

typedef enum {
    AUDIO_RECORDER_FRONTEND_BYPASS = 0,
    AUDIO_RECORDER_FRONTEND_WN,
    AUDIO_RECORDER_FRONTEND_AFE,
} audio_recorder_frontend_t;

struct audio_play_s {
    esp_asp_handle_t           player;
    enum audio_play_state_e    state;
    esp_gmf_pool_handle_t      pool;
#if CONFIG_AUDIO_HLS_ENABLE
    uint32_t                   hls_last_format;
#endif  /* CONFIG_AUDIO_HLS_ENABLE */
    audio_play_config_t        config;
    uint32_t                   policy_order;
    bool                       policy_paused;
};

struct audio_recorder_s {
    esp_gmf_fifo_handle_t         fifo;
    enum audio_play_state_e       state;
    esp_gmf_task_handle_t         task;
    esp_gmf_pipeline_handle_t     pipe;
#if AV_PROCESSOR_SUPPORT_AFE
    esp_gmf_afe_manager_handle_t  afe_manager;
#endif  /* AV_PROCESSOR_SUPPORT_AFE */
    esp_gmf_pool_handle_t         pool;
#if AV_PROCESSOR_SUPPORT_AFE
    afe_config_t                 *afe_cfg;
#endif  /* AV_PROCESSOR_SUPPORT_AFE */
    srmodel_list_t               *models;
    audio_recorder_frontend_t     frontend;
    audio_recorder_wn_event_t     wn_event;
    audio_recorder_config_t       config;
};

struct audio_feeder_s {
    esp_gmf_pipeline_handle_t  pipe;
    esp_gmf_db_handle_t        fifo;
    esp_gmf_task_handle_t      task;
    esp_gmf_pool_handle_t      pool;
    audio_feeder_config_t      config;
    enum audio_play_state_e  state;
    EventGroupHandle_t         event_group;
    SemaphoreHandle_t          feed_lock;
    bool                       drain_in_progress;
    bool                       drain_error;
    uint32_t                   bytes_since_last_output;
    uint32_t                   last_input_tick;
    uint32_t                   last_output_tick;
    uint32_t                   policy_order;
    bool                       no_output_reported;
};

typedef struct {
    TickType_t deadline_tick;
    bool       finite;
} audio_deadline_t;

typedef struct {
    esp_gmf_pool_handle_t             pool;
    audio_manager_config_t            config;
    esp_audio_render_handle_t         render_handle;
    esp_audio_render_stream_handle_t  stream[AUDIO_RENDER_STREAM_TYPE_MAX];
    bool                              enable_mixer;
    audio_play_handle_t               players[AUDIO_MANAGER_MAX_PLAYERS];
    audio_feeder_handle_t             feeders[AUDIO_MANAGER_MAX_FEEDERS];
    audio_play_handle_t               mixer_playback;
    audio_feeder_handle_t             mixer_feeder;
    uint32_t                          policy_next_order;
} audio_manager_t;

static audio_manager_t  audio_manager;

typedef struct {
    esp_gmf_pool_handle_t      pool;
    esp_gmf_pipeline_handle_t  pipe;
    esp_asp_state_t            state;
    void                      *work_task;
} audio_simple_player_introspect_t;

static const av_processor_audio_info_t *audio_get_rec_io_info(void)
{
    return &audio_manager.config.rec_io.audio_info;
}

static const av_processor_audio_info_t *audio_get_play_io_info(void)
{
    return &audio_manager.config.play_io.audio_info;
}

static const char *audio_player_task_name(audio_play_handle_t player)
{
    if (player == NULL) {
        return "audio_player_task";
    }
    if (audio_manager.enable_mixer && audio_manager.mixer_playback == player) {
        return "audio_player_mixer";
    }
    for (int i = 0; i < AUDIO_MANAGER_MAX_PLAYERS; i++) {
        if (audio_manager.players[i] == player) {
            switch (i) {
                case 0:
                    return "audio_player_0";
                case 1:
                    return "audio_player_1";
                case 2:
                    return "audio_player_2";
                case 3:
                    return "audio_player_3";
                default:
                    break;
            }
        }
    }
    return "audio_player_task";
}

static void audio_fill_gmf_task_cfg(esp_gmf_task_cfg_t *cfg, const audio_task_config_t *task_cfg,
                                    bool requires_large_stack, const char *task_name, const char *module_name);

typedef struct {
    int      priority;
    uint32_t order;
    bool     active;
} audio_policy_candidate_t;

static uint32_t audio_policy_next_order(void)
{
    audio_manager.policy_next_order++;
    if (audio_manager.policy_next_order == 0) {
        audio_manager.policy_next_order++;
    }
    return audio_manager.policy_next_order;
}

static bool audio_policy_candidate_beats(audio_policy_candidate_t lhs, audio_policy_candidate_t rhs)
{
    if (!lhs.active) {
        return false;
    }
    if (!rhs.active) {
        return true;
    }
    if (lhs.priority != rhs.priority) {
        return lhs.priority > rhs.priority;
    }
    return lhs.order < rhs.order;
}

static bool audio_policy_player_is_mixer_unit(audio_play_handle_t player)
{
    return audio_manager.enable_mixer && audio_manager.mixer_playback == player;
}

static bool audio_policy_feeder_is_mixer_unit(audio_feeder_handle_t feeder)
{
    return audio_manager.enable_mixer && audio_manager.mixer_feeder == feeder;
}

static audio_policy_candidate_t audio_policy_player_candidate(audio_play_handle_t player)
{
    audio_policy_candidate_t candidate = {
        .priority = INT_MIN,
        .order = UINT32_MAX,
        .active = false,
    };
    if (player == NULL) {
        return candidate;
    }
    candidate.priority = player->config.priority;
    candidate.order = player->policy_order ? player->policy_order : UINT32_MAX;
    candidate.active = player->state == AUDIO_RUN_STATE_PLAYING;
    if (audio_policy_player_is_mixer_unit(player) && audio_manager.mixer_feeder) {
        audio_feeder_handle_t feeder = audio_manager.mixer_feeder;
        if (feeder->config.priority > candidate.priority) {
            candidate.priority = feeder->config.priority;
        }
        if (feeder->policy_order && feeder->policy_order < candidate.order) {
            candidate.order = feeder->policy_order;
        }
        candidate.active = candidate.active || feeder->state == AUDIO_RUN_STATE_PLAYING || feeder->drain_in_progress;
    }
    return candidate;
}

static audio_policy_candidate_t audio_policy_feeder_candidate(audio_feeder_handle_t feeder)
{
    audio_policy_candidate_t candidate = {
        .priority = INT_MIN,
        .order = UINT32_MAX,
        .active = false,
    };
    if (feeder == NULL) {
        return candidate;
    }
    candidate.priority = feeder->config.priority;
    candidate.order = feeder->policy_order ? feeder->policy_order : UINT32_MAX;
    candidate.active = feeder->state == AUDIO_RUN_STATE_PLAYING || feeder->drain_in_progress;
    if (audio_policy_feeder_is_mixer_unit(feeder) && audio_manager.mixer_playback) {
        audio_play_handle_t player = audio_manager.mixer_playback;
        if (player->config.priority > candidate.priority) {
            candidate.priority = player->config.priority;
        }
        if (player->policy_order && player->policy_order < candidate.order) {
            candidate.order = player->policy_order;
        }
        candidate.active = candidate.active || player->state == AUDIO_RUN_STATE_PLAYING;
    }
    return candidate;
}

static audio_policy_candidate_t audio_policy_best_candidate(void)
{
    audio_policy_candidate_t best = {
        .priority = INT_MIN,
        .order = UINT32_MAX,
        .active = false,
    };
    if (audio_manager.enable_mixer && (audio_manager.mixer_playback || audio_manager.mixer_feeder)) {
        audio_policy_candidate_t mixer = audio_manager.mixer_playback ?
                                         audio_policy_player_candidate(audio_manager.mixer_playback) :
                                         audio_policy_feeder_candidate(audio_manager.mixer_feeder);
        if (audio_policy_candidate_beats(mixer, best)) {
            best = mixer;
        }
    }
    for (int i = 0; i < AUDIO_MANAGER_MAX_PLAYERS; i++) {
        audio_play_handle_t player = audio_manager.players[i];
        if (player == NULL || audio_policy_player_is_mixer_unit(player)) {
            continue;
        }
        audio_policy_candidate_t candidate = audio_policy_player_candidate(player);
        if (audio_policy_candidate_beats(candidate, best)) {
            best = candidate;
        }
    }
    for (int i = 0; i < AUDIO_MANAGER_MAX_FEEDERS; i++) {
        audio_feeder_handle_t feeder = audio_manager.feeders[i];
        if (feeder == NULL || audio_policy_feeder_is_mixer_unit(feeder)) {
            continue;
        }
        audio_policy_candidate_t candidate = audio_policy_feeder_candidate(feeder);
        if (audio_policy_candidate_beats(candidate, best)) {
            best = candidate;
        }
    }
    return best;
}

static bool audio_policy_candidate_is_winner(audio_policy_candidate_t candidate)
{
    if (!candidate.active) {
        return false;
    }
    audio_policy_candidate_t best = audio_policy_best_candidate();
    return best.active && best.priority == candidate.priority && best.order == candidate.order;
}

static bool audio_policy_can_player_output(audio_play_handle_t player)
{
    return audio_policy_candidate_is_winner(audio_policy_player_candidate(player));
}

static bool audio_policy_can_feeder_output(audio_feeder_handle_t feeder)
{
    return audio_policy_candidate_is_winner(audio_policy_feeder_candidate(feeder));
}

static bool audio_policy_can_feeder_accept(audio_feeder_handle_t feeder)
{
    if (feeder == NULL) {
        return false;
    }
    audio_policy_candidate_t self = audio_policy_feeder_candidate(feeder);
    if (!self.active) {
        self.active = true;
        if (self.order == UINT32_MAX) {
            self.order = audio_manager.policy_next_order + 1;
        }
    }
    audio_policy_candidate_t best = audio_policy_best_candidate();
    return !best.active || self.priority > best.priority ||
           (self.priority == best.priority && self.order <= best.order);
}

static bool audio_manager_register_player(audio_play_handle_t player)
{
    for (int i = 0; i < AUDIO_MANAGER_MAX_PLAYERS; i++) {
        if (audio_manager.players[i] == player) {
            return true;
        }
        if (audio_manager.players[i] == NULL) {
            audio_manager.players[i] = player;
            return true;
        }
    }
    ESP_LOGE(TAG, "No free player slot in audio manager");
    return false;
}

static void audio_manager_unregister_player(audio_play_handle_t player)
{
    for (int i = 0; i < AUDIO_MANAGER_MAX_PLAYERS; i++) {
        if (audio_manager.players[i] == player) {
            audio_manager.players[i] = NULL;
            break;
        }
    }
    if (audio_manager.mixer_playback == player) {
        audio_manager.mixer_playback = NULL;
    }
}

static bool audio_manager_register_feeder(audio_feeder_handle_t feeder)
{
    for (int i = 0; i < AUDIO_MANAGER_MAX_FEEDERS; i++) {
        if (audio_manager.feeders[i] == feeder) {
            return true;
        }
        if (audio_manager.feeders[i] == NULL) {
            audio_manager.feeders[i] = feeder;
            return true;
        }
    }
    ESP_LOGE(TAG, "No free feeder slot in audio manager");
    return false;
}

static void audio_manager_unregister_feeder(audio_feeder_handle_t feeder)
{
    for (int i = 0; i < AUDIO_MANAGER_MAX_FEEDERS; i++) {
        if (audio_manager.feeders[i] == feeder) {
            audio_manager.feeders[i] = NULL;
            break;
        }
    }
    if (audio_manager.mixer_feeder == feeder) {
        audio_manager.mixer_feeder = NULL;
    }
}

static bool audio_manager_any_playback_playing(void)
{
    for (int i = 0; i < AUDIO_MANAGER_MAX_PLAYERS; i++) {
        audio_play_handle_t player = audio_manager.players[i];
        if (player && player->state == AUDIO_RUN_STATE_PLAYING) {
            return true;
        }
    }
    return false;
}

static bool audio_manager_any_feeder_playing(void)
{
    for (int i = 0; i < AUDIO_MANAGER_MAX_FEEDERS; i++) {
        audio_feeder_handle_t feeder = audio_manager.feeders[i];
        if (feeder && feeder->state == AUDIO_RUN_STATE_PLAYING) {
            return true;
        }
    }
    return false;
}

static bool audio_manager_any_feeder_draining(void)
{
    for (int i = 0; i < AUDIO_MANAGER_MAX_FEEDERS; i++) {
        audio_feeder_handle_t feeder = audio_manager.feeders[i];
        if (feeder && feeder->drain_in_progress) {
            return true;
        }
    }
    return false;
}

static void audio_policy_pause_lower_priority_players(audio_play_handle_t requester)
{
    audio_policy_candidate_t request = audio_policy_player_candidate(requester);
    if (!request.active) {
        request.active = true;
    }
    for (int i = 0; i < AUDIO_MANAGER_MAX_PLAYERS; i++) {
        audio_play_handle_t player = audio_manager.players[i];
        if (player == NULL || player == requester || player->state != AUDIO_RUN_STATE_PLAYING) {
            continue;
        }
        audio_policy_candidate_t candidate = audio_policy_player_candidate(player);
        if (candidate.priority >= request.priority) {
            continue;
        }
        esp_err_t err = esp_audio_simple_player_pause(player->player);
        if (err == ESP_OK) {
            player->state = AUDIO_RUN_STATE_PAUSED;
            player->policy_paused = true;
            ESP_LOGI(TAG, "Policy paused player, priority:%d < %d", candidate.priority, request.priority);
        } else {
            ESP_LOGW(TAG, "Failed to policy pause player: %s", esp_err_to_name(err));
        }
    }
}

static void audio_policy_resume_paused_players(void)
{
    audio_policy_candidate_t best = audio_policy_best_candidate();
    audio_play_handle_t resume = NULL;
    audio_policy_candidate_t resume_candidate = {
        .priority = INT_MIN,
        .order = UINT32_MAX,
        .active = false,
    };
    for (int i = 0; i < AUDIO_MANAGER_MAX_PLAYERS; i++) {
        audio_play_handle_t player = audio_manager.players[i];
        if (player == NULL || !player->policy_paused || player->state != AUDIO_RUN_STATE_PAUSED) {
            continue;
        }
        audio_policy_candidate_t candidate = audio_policy_player_candidate(player);
        candidate.active = true;
        if (best.active && (candidate.priority < best.priority ||
                (candidate.priority == best.priority && candidate.order > best.order))) {
            continue;
        }
        if (audio_policy_candidate_beats(candidate, resume_candidate)) {
            resume = player;
            resume_candidate = candidate;
        }
    }
    if (resume == NULL) {
        return;
    }
    esp_err_t err = esp_audio_simple_player_resume(resume->player);
    if (err == ESP_OK) {
        resume->state = AUDIO_RUN_STATE_PLAYING;
        resume->policy_paused = false;
        ESP_LOGI(TAG, "Policy resumed player, priority:%d", resume->config.priority);
    } else {
        ESP_LOGW(TAG, "Failed to policy resume player: %s", esp_err_to_name(err));
    }
}

static void feeder_notify_event(audio_feeder_handle_t fd, audio_feeder_event_id_t id, esp_err_t err)
{
    if (fd == NULL || fd->config.event_cb == NULL) {
        return;
    }
    audio_feeder_event_t event = {
        .id = id,
        .err = err,
    };
    fd->config.event_cb(fd, &event, fd->config.event_cb_ctx);
}

static void feeder_mark_input(audio_feeder_handle_t fd, uint32_t bytes)
{
    if (fd == NULL || bytes == 0) {
        return;
    }
    fd->last_input_tick = xTaskGetTickCount();
    fd->bytes_since_last_output += bytes;
}

static void feeder_mark_output(audio_feeder_handle_t fd)
{
    if (fd == NULL) {
        return;
    }
    fd->last_output_tick = xTaskGetTickCount();
    fd->bytes_since_last_output = 0;
    fd->no_output_reported = false;
}

static void feeder_check_no_output(audio_feeder_handle_t fd)
{
    if (fd == NULL || fd->config.no_output_timeout_ms == 0 || fd->no_output_reported) {
        return;
    }
    if (fd->state != AUDIO_RUN_STATE_PLAYING || fd->drain_in_progress || fd->bytes_since_last_output == 0) {
        return;
    }
    if (fd->config.no_output_min_bytes > 0 && fd->bytes_since_last_output < fd->config.no_output_min_bytes) {
        return;
    }

    uint32_t now = xTaskGetTickCount();
    uint32_t output_elapsed_ms = (uint32_t)((now - fd->last_output_tick) * portTICK_PERIOD_MS);
    if (output_elapsed_ms < fd->config.no_output_timeout_ms) {
        return;
    }
    fd->no_output_reported = true;
    ESP_LOGW(TAG, "Feeder no output for %" PRIu32 " ms after %" PRIu32 " bytes input",
             output_elapsed_ms, fd->bytes_since_last_output);
    feeder_notify_event(fd, AUDIO_FEEDER_EVENT_NO_OUTPUT, ESP_ERR_TIMEOUT);
}

static const char *audio_recorder_frontend_to_str(audio_recorder_frontend_t frontend)
{
    switch (frontend) {
        case AUDIO_RECORDER_FRONTEND_WN:  return "ai_wn";
        case AUDIO_RECORDER_FRONTEND_AFE: return "ai_afe";
        case AUDIO_RECORDER_FRONTEND_BYPASS:
        default:                          return "bypass";
    }
}

static bool recorder_target_support_wn(void)
{
#if CONFIG_IDF_TARGET_ESP32 || CONFIG_IDF_TARGET_ESP32S3 || CONFIG_IDF_TARGET_ESP32P4 || \
    CONFIG_IDF_TARGET_ESP32C3 || CONFIG_IDF_TARGET_ESP32C5 || CONFIG_IDF_TARGET_ESP32C6 || \
    CONFIG_IDF_TARGET_ESP32S2
    return true;
#else
    return false;
#endif
}

static bool recorder_target_support_afe(void)
{
#if AV_PROCESSOR_SUPPORT_AFE
    return true;
#else
    return false;
#endif
}

static bool recorder_frontend_uses_processed_pcm(audio_recorder_frontend_t frontend)
{
    return frontend != AUDIO_RECORDER_FRONTEND_BYPASS;
}

static const char *recorder_get_input_format(void)
{
    static char fallback_layout[8] = {0};

    if (audio_manager.config.mic_layout[0] != '\0') {
        return audio_manager.config.mic_layout;
    }
    int channels = audio_get_rec_io_info()->channels;
    if (channels <= 0) {
        channels = 1;
    }
    if (channels > (int)(sizeof(fallback_layout) - 1)) {
        channels = sizeof(fallback_layout) - 1;
    }
    memset(fallback_layout, 'M', channels);
    fallback_layout[channels] = '\0';
    return fallback_layout;
}

static uint32_t recorder_get_afe_algo_mask(const av_processor_afe_config_t *cfg)
{
    return cfg ? cfg->mode.afe.algo_mask : 0;
}

static uint32_t recorder_get_custom_algo_mask(const av_processor_afe_config_t *cfg)
{
    return cfg ? cfg->mode.custom.algo_mask : 0;
}

static esp_err_t recorder_select_frontend(audio_recorder_handle_t rec, audio_recorder_frontend_t *frontend)
{
    const av_processor_afe_config_t *cfg = &rec->config.afe_config;
    bool want_afe = cfg && cfg->frontend_type == AV_PROCESSOR_FRONTEND_TYPE_AFE;
    uint32_t afe_algo_mask = want_afe ? recorder_get_afe_algo_mask(cfg) : 0;
    uint32_t custom_algo_mask = want_afe ? 0 : recorder_get_custom_algo_mask(cfg);
    bool want_wakenet = (custom_algo_mask & AV_PROCESSOR_CUSTOM_FLAG_WAKENET_ENABLE) != 0;
    bool has_afe_request = afe_algo_mask != 0;
    bool explicit_request = want_afe || want_wakenet || has_afe_request;

    if (!frontend) {
        return ESP_ERR_INVALID_ARG;
    }

    if (!explicit_request) {
        *frontend = AUDIO_RECORDER_FRONTEND_BYPASS;
        return ESP_OK;
    }

    if (want_afe && want_wakenet) {
        ESP_LOGE(TAG, "Built-in ai_afe and standalone ai_wn are mutually exclusive");
        return ESP_ERR_INVALID_ARG;
    }

    if (want_afe) {
        if (!recorder_target_support_afe()) {
            ESP_LOGE(TAG, "Requested ai_afe, but current target does not support it");
            return ESP_ERR_NOT_SUPPORTED;
        }
        *frontend = AUDIO_RECORDER_FRONTEND_AFE;
        return ESP_OK;
    }

    if (has_afe_request) {
        ESP_LOGE(TAG, "AFE flags were set, but `frontend_type` is not `AV_PROCESSOR_FRONTEND_TYPE_AFE`");
        return ESP_ERR_INVALID_ARG;
    }

    if (custom_algo_mask & ~AV_PROCESSOR_CUSTOM_FLAG_WAKENET_ENABLE) {
        ESP_LOGE(TAG, "Unsupported custom algorithm mask: 0x%" PRIx32, custom_algo_mask);
        return ESP_ERR_NOT_SUPPORTED;
    }

    if (want_wakenet) {
        if (!recorder_target_support_wn()) {
            ESP_LOGE(TAG, "Requested WakeNet, but current target does not support ai_wn");
            return ESP_ERR_NOT_SUPPORTED;
        }
        *frontend = AUDIO_RECORDER_FRONTEND_WN;
        return ESP_OK;
    }

    *frontend = AUDIO_RECORDER_FRONTEND_BYPASS;
    return ESP_OK;
}

static esp_err_t recorder_validate_frontend(audio_recorder_frontend_t frontend)
{
    const av_processor_audio_info_t *rec_info = audio_get_rec_io_info();
    if (frontend == AUDIO_RECORDER_FRONTEND_WN &&
        (rec_info->sample_rate != 16000 || rec_info->sample_bits != 16)) {
        ESP_LOGE(TAG, "ai_wn currently requires 16 kHz / 16-bit input, record I/O format is %" PRIu32 " Hz / %u-bit",
                 rec_info->sample_rate, rec_info->sample_bits);
        return ESP_ERR_NOT_SUPPORTED;
    }
    return ESP_OK;
}

static inline esp_opus_enc_frame_duration_t convert_opus_dec_frame_duration(int frame_duration)
{
    switch (frame_duration) {
        case 2:
            return ESP_OPUS_DEC_FRAME_DURATION_2_5_MS;
        case 5:
            return ESP_OPUS_DEC_FRAME_DURATION_5_MS;
        case 10:
            return ESP_OPUS_DEC_FRAME_DURATION_10_MS;
        case 20:
            return ESP_OPUS_DEC_FRAME_DURATION_20_MS;
        case 40:
            return ESP_OPUS_DEC_FRAME_DURATION_40_MS;
        case 60:
            return ESP_OPUS_DEC_FRAME_DURATION_60_MS;
        case 80:
            return ESP_OPUS_DEC_FRAME_DURATION_80_MS;
        case 100:
            return ESP_OPUS_DEC_FRAME_DURATION_100_MS;
        case 120:
            return ESP_OPUS_DEC_FRAME_DURATION_120_MS;
        default:
            return ESP_OPUS_DEC_FRAME_DURATION_INVALID;
    }
}

static inline esp_opus_enc_frame_duration_t convert_opus_enc_frame_duration(int frame_duration)
{
    switch (frame_duration) {
        case 2:
            return ESP_OPUS_ENC_FRAME_DURATION_2_5_MS;
        case 5:
            return ESP_OPUS_ENC_FRAME_DURATION_5_MS;
        case 10:
            return ESP_OPUS_ENC_FRAME_DURATION_10_MS;
        case 20:
            return ESP_OPUS_ENC_FRAME_DURATION_20_MS;
        case 40:
            return ESP_OPUS_ENC_FRAME_DURATION_40_MS;
        case 60:
            return ESP_OPUS_ENC_FRAME_DURATION_60_MS;
        case 80:
            return ESP_OPUS_ENC_FRAME_DURATION_80_MS;
        case 100:
            return ESP_OPUS_ENC_FRAME_DURATION_100_MS;
        case 120:
            return ESP_OPUS_ENC_FRAME_DURATION_120_MS;
        default:
            return ESP_OPUS_ENC_FRAME_DURATION_ARG;
    }
}

static int audio_play_configure_output_pipeline(esp_asp_handle_t handle, void *ctx)
{
    audio_play_handle_t player = (audio_play_handle_t)ctx;
    esp_asp_handle_t asp = player && player->player ? player->player : handle;
    esp_gmf_pipeline_handle_t pipeline = NULL;
    esp_err_t ret = esp_audio_simple_player_get_pipeline(asp, &pipeline);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to get simple player pipeline");
    const av_processor_audio_info_t *play_info = audio_get_play_io_info();
    ret = av_processor_pipeline_set_dest_rate_if_present(pipeline, "aud_rate_cvt", play_info->sample_rate);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to set player rate converter destination rate");
    ret = av_processor_pipeline_set_dest_channel_if_present(pipeline, "aud_ch_cvt", play_info->channels);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to set player channel converter channels");
    ret = av_processor_pipeline_set_dest_bits_if_present(pipeline, "aud_bit_cvt", play_info->sample_bits);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to set player bit converter bits");
    return ESP_OK;
}

#if CONFIG_AUDIO_HLS_ENABLE
static int audio_play_get_simple_player_dest_rate(void)
{
    const av_processor_audio_info_t *play_info = audio_get_play_io_info();
    return play_info->sample_rate > 0 ? play_info->sample_rate : 16000;
}

static int audio_play_get_simple_player_dest_channels(void)
{
    const av_processor_audio_info_t *play_info = audio_get_play_io_info();
    return play_info->channels > 0 ? play_info->channels : 1;
}

static int audio_play_get_simple_player_dest_bits(void)
{
    const av_processor_audio_info_t *play_info = audio_get_play_io_info();
    return play_info->sample_bits > 0 ? play_info->sample_bits : 16;
}

static int audio_play_hls_media_type_cb(esp_hls_file_seg_info_t *info, void *ctx)
{
    audio_play_handle_t player = (audio_play_handle_t)ctx;
    if (!player || !player->player || !info) {
        return ESP_ERR_INVALID_ARG;
    }
    if (player->hls_last_format == info->format) {
        return ESP_OK;
    }

    esp_gmf_pipeline_handle_t pipeline = NULL;
    esp_gmf_element_handle_t dec_el = NULL;
    esp_err_t ret = esp_audio_simple_player_get_pipeline(player->player, &pipeline);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ret;}, "Failed to get simple player pipeline for HLS");
    ret = esp_gmf_pipeline_get_el_by_name(pipeline, "aud_dec", &dec_el);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ret;}, "Failed to get decoder element for HLS");

    esp_gmf_info_sound_t music_info = {
        .sample_rates = audio_play_get_simple_player_dest_rate(),
        .channels = audio_play_get_simple_player_dest_channels(),
        .bits = audio_play_get_simple_player_dest_bits(),
        .format_id = info->format,
    };
    if (info->format == ESP_FOURCC_TO_INT('T', 'S', ' ', ' ')) {
        music_info.format_id = ESP_FOURCC_M2TS;
    }

    ret = esp_gmf_audio_dec_reconfig_by_sound_info(dec_el, &music_info);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ret;}, "Failed to reconfigure decoder for HLS segment");
    player->hls_last_format = info->format;
    ESP_LOGI(TAG, "HLS segment format detected: %s", ESP_FOURCC_TO_STR(info->format));
    return ESP_OK;
}

static esp_err_t audio_play_register_hls_io(audio_play_handle_t player)
{
    esp_gmf_pool_handle_t player_pool = NULL;
    esp_gmf_io_handle_t hls_io = NULL;
    esp_err_t ret = esp_audio_simple_player_get_pool(player->player, &player_pool);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to get simple player pool");

    esp_hls_io_cfg_t hls_cfg = {
        .pool = player_pool,
        .name = "io_hls",
        .file_seg_cb = audio_play_hls_media_type_cb,
        .ctx = player,
    };
    ret = esp_gmf_io_hls_init(&hls_cfg, &hls_io);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to initialize HLS IO");

    ret = esp_audio_simple_player_register_io(player->player, hls_io);
    if (ret != ESP_OK) {
        esp_gmf_obj_delete(hls_io);
        ESP_LOGE(TAG, "Failed to register HLS IO");
        return ESP_FAIL;
    }
    return ESP_OK;
}
#endif  /* CONFIG_AUDIO_HLS_ENABLE */

static esp_err_t audio_manager_write_output(uint8_t *data, int data_size)
{
    if (audio_manager.config.play_io.write_cb) {
        return audio_manager.config.play_io.write_cb(data, data_size, audio_manager.config.play_io.write_ctx);
    }
    ESP_LOGE(TAG, "No playback output is configured");
    return ESP_ERR_INVALID_STATE;
}

static esp_err_t audio_manager_drain_output(uint32_t timeout_ms)
{
    if (audio_manager.config.play_io.drain_cb) {
        return audio_manager.config.play_io.drain_cb(timeout_ms, audio_manager.config.play_io.drain_ctx);
    }
    ESP_LOGE(TAG, "No playback drain callback is configured");
    return ESP_ERR_NOT_SUPPORTED;
}

static audio_deadline_t audio_deadline_make(uint32_t timeout_ms)
{
    audio_deadline_t deadline = {
        .deadline_tick = 0,
        .finite = timeout_ms != AUDIO_DRAIN_WAIT_FOREVER_MS,
    };
    if (deadline.finite) {
        deadline.deadline_tick = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms);
    }
    return deadline;
}

static TickType_t audio_deadline_to_ticks(audio_deadline_t deadline)
{
    if (!deadline.finite) {
        return portMAX_DELAY;
    }
    TickType_t now = xTaskGetTickCount();
    if ((int32_t)(deadline.deadline_tick - now) <= 0) {
        return 0;
    }
    return deadline.deadline_tick - now;
}

static bool audio_deadline_expired(audio_deadline_t deadline)
{
    if (!deadline.finite) {
        return false;
    }
    return (int32_t)(xTaskGetTickCount() - deadline.deadline_tick) >= 0;
}

static uint32_t audio_deadline_remaining_ms(audio_deadline_t deadline)
{
    TickType_t ticks = audio_deadline_to_ticks(deadline);
    return ticks == portMAX_DELAY ? AUDIO_DRAIN_WAIT_FOREVER_MS : (uint32_t)(ticks * portTICK_PERIOD_MS);
}

static esp_err_t audio_wait_feeder_render_drain(audio_deadline_t deadline)
{
    if (!audio_manager.enable_mixer) {
        return ESP_OK;
    }
    if (audio_manager.stream[AUDIO_RENDER_STREAM_FEEDER] == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    while (true) {
        uint32_t latency_ms = 0;
        esp_audio_render_err_t render_ret =
            esp_audio_render_stream_get_latency(audio_manager.stream[AUDIO_RENDER_STREAM_FEEDER], &latency_ms);
        if (render_ret != ESP_AUDIO_RENDER_ERR_OK) {
            ESP_LOGE(TAG, "Failed to get feeder render latency, ret:%d", render_ret);
            return ESP_FAIL;
        }
        if (latency_ms == 0) {
            break;
        }
        if (audio_deadline_expired(deadline)) {
            return ESP_ERR_TIMEOUT;
        }
        uint32_t wait_ms = latency_ms < AUDIO_RENDER_DRAIN_POLL_MS ? latency_ms : AUDIO_RENDER_DRAIN_POLL_MS;
        vTaskDelay(pdMS_TO_TICKS(wait_ms ? wait_ms : AUDIO_RENDER_DRAIN_POLL_MS));
    }
    if (!audio_deadline_expired(deadline)) {
        uint32_t remaining_ms = audio_deadline_remaining_ms(deadline);
        uint32_t settle_ms = remaining_ms == AUDIO_DRAIN_WAIT_FOREVER_MS || remaining_ms > AUDIO_RENDER_DRAIN_SETTLE_MS ?
                             AUDIO_RENDER_DRAIN_SETTLE_MS : remaining_ms;
        if (settle_ms > 0) {
            vTaskDelay(pdMS_TO_TICKS(settle_ms));
        }
    }
    return audio_deadline_expired(deadline) ? ESP_ERR_TIMEOUT : ESP_OK;
}

static esp_err_t audio_manager_read_input(uint8_t *data, int data_size)
{
    if (audio_manager.config.rec_io.read_cb) {
        return audio_manager.config.rec_io.read_cb(data, data_size, audio_manager.config.rec_io.read_ctx);
    }
    ESP_LOGE(TAG, "No record input is configured");
    return ESP_ERR_INVALID_STATE;
}

static int audio_render_write_hdlr(uint8_t *pcm_data, uint32_t len, void *ctx)
{
    bool playback_playing = audio_manager_any_playback_playing();
    bool feeder_playing = audio_manager_any_feeder_playing();
    bool feeder_draining = audio_manager_any_feeder_draining();
    audio_policy_candidate_t mixer = audio_manager.mixer_playback ?
                                     audio_policy_player_candidate(audio_manager.mixer_playback) :
                                     audio_policy_feeder_candidate(audio_manager.mixer_feeder);
    if ((!playback_playing && !feeder_playing && !feeder_draining) ||
            !audio_policy_candidate_is_winner(mixer)) {
        ESP_LOGD(TAG, "Audio playback and feeder are not playing, skip write");
        return ESP_OK;
    }
    ESP_LOGD(TAG, "Audio render write handler, data size: %ld", len);
    return audio_manager_write_output(pcm_data, len);
}

static int audio_play_out_data_callback(uint8_t *data, int data_size, void *ctx)
{
    audio_play_handle_t player = (audio_play_handle_t)ctx;
    if (player->state != AUDIO_RUN_STATE_PLAYING || !audio_policy_can_player_output(player)) {
        ESP_LOGD(TAG, "Audio playback is not playing, skip write");
        return ESP_OK;
    }
    if (audio_manager.enable_mixer) {
        if (audio_manager.mixer_playback != player) {
            ESP_LOGD(TAG, "Playback handle bypasses mixer and writes directly");
            return audio_manager_write_output(data, data_size);
        }
        esp_audio_render_stream_write(audio_manager.stream[AUDIO_RENDER_STREAM_PLAYBACK], data, data_size);
    } else {
        return audio_manager_write_output(data, data_size);
    }
    return ESP_OK;
}

static int audio_play_event_callback(esp_asp_event_pkt_t *event, void *ctx)
{
    audio_play_handle_t player = (audio_play_handle_t)ctx;
    if (event->type == ESP_ASP_EVENT_TYPE_MUSIC_INFO) {
        esp_asp_music_info_t info = {0};
        memcpy(&info, event->payload, event->payload_size);
        ESP_LOGI(TAG, "Get info, rate:%d, channels:%d, bits:%d", info.sample_rate, info.channels, info.bits);
    } else if (event->type == ESP_ASP_EVENT_TYPE_STATE) {
        esp_asp_state_t st = 0;
        memcpy(&st, event->payload, event->payload_size);
        ESP_LOGI(TAG, "Playback event: Get State, %d,%s", st, esp_audio_simple_player_state_to_str(st));
        if (((st == ESP_ASP_STATE_STOPPED) || (st == ESP_ASP_STATE_FINISHED) || (st == ESP_ASP_STATE_ERROR))) {
            player->state = AUDIO_RUN_STATE_IDLE;
            player->policy_paused = false;
            audio_policy_resume_paused_players();
        }
        if (player->config.event_cb) {
            audio_play_state_t state = AUDIO_PLAY_STATE_IDLE;
            if (st == ESP_ASP_STATE_STOPPED) {
                state = AUDIO_PLAY_STATE_STOPPED;
            } else if (st == ESP_ASP_STATE_FINISHED) {
                state = AUDIO_PLAY_STATE_FINISHED;
            } else if (st == ESP_ASP_STATE_ERROR) {
                state = AUDIO_PLAY_STATE_ERROR;
            } else if (st == ESP_ASP_STATE_RUNNING) {
                state = AUDIO_PLAY_STATE_PLAYING;
            } else if (st == ESP_ASP_STATE_PAUSED) {
                state = AUDIO_PLAY_STATE_PAUSED;
            }
            player->config.event_cb(state, player->config.event_cb_ctx);
        }
    }
    return ESP_OK;
}

static esp_err_t recorder_pipeline_event(esp_gmf_event_pkt_t *event, void *ctx)
{
    ESP_LOGD(TAG, "CB: RECV Pipeline EVT: el:%s-%p, type:%d, sub:%s, payload:%p, size:%d,%p",
             OBJ_GET_TAG(event->from), event->from, event->type, esp_gmf_event_get_state_str(event->sub),
             event->payload, event->payload_size, ctx);
    return ESP_OK;
}

static esp_err_t feeder_pipeline_event(esp_gmf_event_pkt_t *event, void *ctx)
{
    audio_feeder_handle_t fd = (audio_feeder_handle_t)ctx;
    ESP_LOGD(TAG, "CB: RECV Feeder Pipeline EVT: el:%s-%p, type:%d, sub:%s, payload:%p, size:%d,%p",
             OBJ_GET_TAG(event->from), event->from, event->type, esp_gmf_event_get_state_str(event->sub),
             event->payload, event->payload_size, ctx);
    if (fd && fd->event_group &&
        event->type == ESP_GMF_EVT_TYPE_CHANGE_STATE) {
        if (event->sub == ESP_GMF_EVENT_STATE_FINISHED) {
            xEventGroupSetBits(fd->event_group, AUDIO_FEEDER_PIPELINE_DONE_BIT);
        } else if (event->sub == ESP_GMF_EVENT_STATE_ERROR) {
            xEventGroupSetBits(fd->event_group, AUDIO_FEEDER_PIPELINE_ERR_BIT);
            feeder_notify_event(fd, AUDIO_FEEDER_EVENT_PIPELINE_ERROR, ESP_FAIL);
        }
    }
    return ESP_OK;
}

static int recorder_outport_acquire_write(void *handle, esp_gmf_data_bus_block_t *blk, int wanted_size, int block_ticks)
{
    return ESP_GMF_IO_OK;
}

static int recorder_outport_release_write(void *handle, esp_gmf_data_bus_block_t *blk, int block_ticks)
{
    audio_recorder_handle_t rec = (audio_recorder_handle_t)handle;
    esp_gmf_data_bus_block_t _blk = {0};
    int ret = esp_gmf_fifo_acquire_write(rec->fifo, &_blk, blk->valid_size, block_ticks);
    if (ret < 0) {
        ESP_LOGE(TAG, "%s|%d, Fifo acquire write failed, ret: %d", __func__, __LINE__, ret);
        if (ret == ESP_GMF_IO_ABORT) {
            return ESP_GMF_ERR_ABORT;
        }
        return ESP_FAIL;
    }
    memcpy(_blk.buf, blk->buf, blk->valid_size);

    _blk.valid_size = blk->valid_size;
    ret = esp_gmf_fifo_release_write(rec->fifo, &_blk, block_ticks);
    if (ret != ESP_GMF_ERR_OK) {
        ESP_LOGE(TAG, "Fifo release write failed");
        if (ret == ESP_GMF_IO_ABORT) {
            return ESP_GMF_ERR_ABORT;
        }
        return ESP_FAIL;
    }
    return blk->valid_size;
}

static int recorder_inport_acquire_read(void *handle, esp_gmf_data_bus_block_t *blk, int wanted_size, int block_ticks)
{
    esp_err_t ret = audio_manager_read_input(blk->buf, wanted_size);
    if (ret != ESP_OK) {
        return ESP_FAIL;
    }
    blk->valid_size = wanted_size;
#if CONFIG_MEDIA_DUMP_ENABLE && CONFIG_MEDIA_DUMP_AUDIO_BEFORE_AEC
    media_dump_feed(NULL, (uint8_t *)blk->buf, blk->valid_size);
#endif  /* CONFIG_MEDIA_DUMP_ENABLE && CONFIG_MEDIA_DUMP_AUDIO_BEFORE_AEC */
    return ESP_GMF_IO_OK;
}

static int recorder_inport_release_read(void *handle, esp_gmf_data_bus_block_t *blk, int block_ticks)
{
    return ESP_GMF_IO_OK;
}

static void esp_gmf_wn_event_cb(esp_gmf_element_handle_t handle, int32_t trigger_ch, void *user_data)
{
    (void)handle;
    audio_recorder_handle_t rec = (audio_recorder_handle_t)user_data;
    rec->wn_event.trigger_ch = trigger_ch;
    ESP_LOGI(TAG, "Wake word detected on channel %" PRIi32, trigger_ch);
    if (rec->config.recorder_event_cb) {
        rec->config.recorder_event_cb(rec, &rec->wn_event, rec->config.recorder_ctx);
    }
}

#if AV_PROCESSOR_SUPPORT_AFE
static void esp_gmf_afe_event_cb(esp_gmf_obj_handle_t obj, esp_gmf_afe_evt_t *event, void *user_data)
{
    audio_recorder_handle_t rec = (audio_recorder_handle_t)user_data;
    if (rec->config.recorder_event_cb) {
        rec->config.recorder_event_cb(rec, (void *)event, rec->config.recorder_ctx);
    }
    av_processor_afe_config_t *cfg = &rec->config.afe_config;
    uint32_t afe_algo_mask = recorder_get_afe_algo_mask(cfg);
    bool wakeup_mode = (afe_algo_mask & AV_PROCESSOR_AFE_FLAG_AI_MODE_WAKEUP) != 0;
    bool handle_vcmd = wakeup_mode && (afe_algo_mask & AV_PROCESSOR_AFE_FLAG_VCMD_DETECT_ENABLE);

    switch (event->type) {
        case ESP_GMF_AFE_EVT_WAKEUP_START: {
            if (handle_vcmd) {
                esp_gmf_afe_vcmd_detection_cancel(obj);
                esp_gmf_afe_vcmd_detection_begin(obj);
            }
            esp_gmf_afe_wakeup_info_t *info = event->event_data;
            if (info != NULL) {
                ESP_LOGI(TAG, "WAKEUP_START [%d : %d]", info->wake_word_index, info->wakenet_model_index);
            } else {
                ESP_LOGI(TAG, "WAKEUP_START");
            }
            break;
        }
        case ESP_GMF_AFE_EVT_WAKEUP_END: {
            if (handle_vcmd) {
                esp_gmf_afe_vcmd_detection_cancel(obj);
            }
            ESP_LOGD(TAG, "WAKEUP_END");
            break;
        }
        case ESP_GMF_AFE_EVT_VAD_START: {
            if (handle_vcmd) {
                esp_gmf_afe_vcmd_detection_cancel(obj);
                esp_gmf_afe_vcmd_detection_begin(obj);
            }
            ESP_LOGD(TAG, "VAD_START");
            break;
        }
        case ESP_GMF_AFE_EVT_VAD_END: {
            if (handle_vcmd) {
                esp_gmf_afe_vcmd_detection_cancel(obj);
            }
            ESP_LOGD(TAG, "VAD_END");
            break;
        }
        case ESP_GMF_AFE_EVT_VCMD_DECT_TIMEOUT: {
            ESP_LOGD(TAG, "VCMD_DECT_TIMEOUT");
            break;
        }
        default: {
            esp_gmf_afe_vcmd_info_t *info = event->event_data;
            ESP_LOGW(TAG, "Command %d, phrase_id %d, prob %f, str: %s",
                     event->type, info->phrase_id, info->prob, info->str);
            break;
        }
    }
}

static esp_err_t recorder_setup_afe_config(audio_recorder_handle_t rec)
{
    av_processor_afe_config_t *cfg = &rec->config.afe_config;
    uint32_t afe_algo_mask = recorder_get_afe_algo_mask(cfg);
    bool wakeup_mode = (afe_algo_mask & AV_PROCESSOR_AFE_FLAG_AI_MODE_WAKEUP) != 0;
    bool aec_enable = (afe_algo_mask & AV_PROCESSOR_AFE_FLAG_AEC_ENABLE) != 0;
    bool ns_enable = (afe_algo_mask & AV_PROCESSOR_AFE_FLAG_NS_ENABLE) != 0;
    bool vad_enable = (afe_algo_mask & AV_PROCESSOR_AFE_FLAG_VAD_ENABLE) != 0;
    bool agc_enable = (afe_algo_mask & AV_PROCESSOR_AFE_FLAG_AGC_ENABLE) != 0;
    bool vcmd_enable = (afe_algo_mask & AV_PROCESSOR_AFE_FLAG_VCMD_DETECT_ENABLE) != 0;

    rec->models = esp_srmodel_init(cfg && cfg->model ? cfg->model : "model");
    if (!rec->models) {
        if (cfg && (wakeup_mode || vcmd_enable)) {
            ESP_LOGE(TAG, "Failed to initialize SR model for requested wakeup or command detection");
            return ESP_FAIL;
        }
        ESP_LOGW(TAG, "No voice wakeup model found");
    }
    rec->afe_cfg = afe_config_init(recorder_get_input_format(), rec->models,
                                   cfg->mode.afe.afe_type, cfg->mode.afe.afe_mode);
    if (!rec->afe_cfg) {
        ESP_LOGE(TAG, "Failed to initialize AFE config");
        return ESP_FAIL;
    }
    rec->afe_cfg->aec_init = aec_enable;
    rec->afe_cfg->ns_init = ns_enable;
    rec->afe_cfg->vad_init = vad_enable;
    if (rec->afe_cfg->vad_init) {
        rec->afe_cfg->vad_mode = cfg ? cfg->mode.afe.vad_mode : 4;
        rec->afe_cfg->vad_min_speech_ms = cfg ? cfg->mode.afe.vad_min_speech_ms : 64;
        rec->afe_cfg->vad_min_noise_ms = cfg ? cfg->mode.afe.vad_min_noise_ms : 1000;
    }
    rec->afe_cfg->agc_init = agc_enable;
    rec->afe_cfg->wakenet_init = wakeup_mode;
    rec->afe_cfg->agc_compression_gain_db = 9;
    rec->afe_cfg->agc_target_level_dbfs = 6;
    rec->afe_cfg->afe_linear_gain = 3;

    esp_gmf_afe_manager_cfg_t afe_manager_cfg = DEFAULT_GMF_AFE_MANAGER_CFG(rec->afe_cfg, NULL, NULL, NULL, NULL);
    if (rec->config.afe_feed_task_config.task_stack > 0) {
        afe_manager_cfg.feed_task_setting.stack_size = rec->config.afe_feed_task_config.task_stack;
    }
    if (rec->config.afe_feed_task_config.task_prio > 0) {
        afe_manager_cfg.feed_task_setting.prio = rec->config.afe_feed_task_config.task_prio;
    }
    if (rec->config.afe_feed_task_config.task_core >= 0) {
        afe_manager_cfg.feed_task_setting.core = rec->config.afe_feed_task_config.task_core;
    }
    if (rec->config.afe_fetch_task_config.task_stack > 0) {
        afe_manager_cfg.fetch_task_setting.stack_size = rec->config.afe_fetch_task_config.task_stack;
    }
    if (rec->config.afe_fetch_task_config.task_prio > 0) {
        afe_manager_cfg.fetch_task_setting.prio = rec->config.afe_fetch_task_config.task_prio;
    }
    if (rec->config.afe_fetch_task_config.task_core >= 0) {
        afe_manager_cfg.fetch_task_setting.core = rec->config.afe_fetch_task_config.task_core;
    }
    esp_err_t ret = esp_gmf_afe_manager_create(&afe_manager_cfg, &rec->afe_manager);
    if (ret != ESP_OK) {
        afe_config_free(rec->afe_cfg);
        rec->afe_cfg = NULL;
        ESP_LOGE(TAG, "Failed to create AFE manager");
        return ESP_FAIL;
    }
    esp_gmf_element_handle_t gmf_afe = NULL;
    esp_gmf_afe_cfg_t gmf_afe_cfg = DEFAULT_GMF_AFE_CFG(rec->afe_manager, esp_gmf_afe_event_cb, rec, rec->models);
    gmf_afe_cfg.vcmd_detect_en = vcmd_enable;
    if (gmf_afe_cfg.vcmd_detect_en) {
        gmf_afe_cfg.vcmd_timeout = cfg ? cfg->mode.afe.vcmd_timeout_ms : 5000;
    }
    if (cfg && wakeup_mode) {
        gmf_afe_cfg.mn_language = cfg->mode.afe.mn_language ? cfg->mode.afe.mn_language : "cn";
        gmf_afe_cfg.wakeup_end = cfg->mode.afe.wakeup_end_time_ms;
        gmf_afe_cfg.wakeup_time = cfg->mode.afe.wakeup_time_ms;
    } else {
        gmf_afe_cfg.wakeup_end = 0;
        gmf_afe_cfg.wakeup_time = 0;
    }

    ret = esp_gmf_afe_init(&gmf_afe_cfg, &gmf_afe);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {goto _quit;}, "Failed to initialize AFE element");

    afe_config_free(rec->afe_cfg);
    rec->afe_cfg = NULL;

    esp_gmf_pool_register_element(rec->pool, gmf_afe, NULL);
    return ESP_OK;

_quit:
    SAFE_CLEANUP(rec->afe_cfg, afe_config_free);
    SAFE_CLEANUP(rec->afe_manager, esp_gmf_afe_manager_destroy);
    return ret;
}
#endif  /* AV_PROCESSOR_SUPPORT_AFE */

static esp_err_t recorder_setup_wn_config(audio_recorder_handle_t rec)
{
    av_processor_afe_config_t *cfg = &rec->config.afe_config;

    rec->models = esp_srmodel_init(cfg && cfg->model ? cfg->model : "model");
    if (!rec->models) {
        ESP_LOGE(TAG, "Failed to initialize SR model for WakeNet");
        return ESP_FAIL;
    }
    esp_gmf_wn_cfg_t gmf_wn_cfg = {
        .models = rec->models,
        .input_format = (char *)recorder_get_input_format(),
    };
    esp_gmf_element_handle_t gmf_wn = NULL;
    esp_err_t ret = esp_gmf_wn_init(&gmf_wn_cfg, &gmf_wn);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ret;}, "Failed to initialize WN element");
    ret = esp_gmf_wn_set_detect_cb(gmf_wn, esp_gmf_wn_event_cb, rec);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ret;}, "Failed to set WN detect callback");
    ret = esp_gmf_pool_register_element(rec->pool, gmf_wn, NULL);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ret;}, "Failed to register WN element");
    return ESP_OK;
}

static void recorder_get_pipeline_config(audio_recorder_frontend_t frontend,
                                         const av_processor_encoder_config_t *encoder_cfg,
                                         const char ***elements, int *element_count,
                                         const char **input_name, const char **output_name)
{
    switch (frontend) {
#if AV_PROCESSOR_SUPPORT_AFE
        case AUDIO_RECORDER_FRONTEND_AFE:
        {
            static const char *afe_pipeline_g711[] = {"ai_afe", "aud_rate_cvt", "aud_enc"};
            static const char *afe_pipeline_opus[] = {"ai_afe", "aud_enc"};
            static const char *afe_pipeline_aac[] = {"ai_afe", "aud_rate_cvt", "aud_ch_cvt", "aud_bit_cvt", "aud_enc"};
            static const char *afe_pipeline_pcm[] = {"ai_afe", "aud_rate_cvt", "aud_ch_cvt", "aud_bit_cvt", "aud_enc"};

            switch (encoder_cfg->format) {
                case AV_PROCESSOR_FORMAT_ID_G711A:
                case AV_PROCESSOR_FORMAT_ID_G711U:
                    *elements = afe_pipeline_g711;
                    *element_count = sizeof(afe_pipeline_g711) / sizeof(afe_pipeline_g711[0]);
                    break;
                case AV_PROCESSOR_FORMAT_ID_OPUS:
                    *elements = afe_pipeline_opus;
                    *element_count = sizeof(afe_pipeline_opus) / sizeof(afe_pipeline_opus[0]);
                    break;
                case AV_PROCESSOR_FORMAT_ID_AAC:
                    *elements = afe_pipeline_aac;
                    *element_count = sizeof(afe_pipeline_aac) / sizeof(afe_pipeline_aac[0]);
                    break;
                case AV_PROCESSOR_FORMAT_ID_PCM:
                default:
                    *elements = afe_pipeline_pcm;
                    *element_count = sizeof(afe_pipeline_pcm) / sizeof(afe_pipeline_pcm[0]);
                    break;
            }
            *input_name = "ai_afe";
            *output_name = (*elements)[*element_count - 1];
            break;
        }
#endif  /* AV_PROCESSOR_SUPPORT_AFE */
        case AUDIO_RECORDER_FRONTEND_WN:
        {
            static const char *wn_pipeline_g711[] = {"ai_wn", "aud_rate_cvt", "aud_enc"};
            static const char *wn_pipeline_opus[] = {"ai_wn", "aud_enc"};
            static const char *wn_pipeline_aac[] = {"ai_wn", "aud_rate_cvt", "aud_ch_cvt", "aud_bit_cvt", "aud_enc"};
            static const char *wn_pipeline_pcm[] = {"ai_wn", "aud_rate_cvt", "aud_ch_cvt", "aud_bit_cvt", "aud_enc"};

            switch (encoder_cfg->format) {
                case AV_PROCESSOR_FORMAT_ID_G711A:
                case AV_PROCESSOR_FORMAT_ID_G711U:
                    *elements = wn_pipeline_g711;
                    *element_count = sizeof(wn_pipeline_g711) / sizeof(wn_pipeline_g711[0]);
                    break;
                case AV_PROCESSOR_FORMAT_ID_OPUS:
                    *elements = wn_pipeline_opus;
                    *element_count = sizeof(wn_pipeline_opus) / sizeof(wn_pipeline_opus[0]);
                    break;
                case AV_PROCESSOR_FORMAT_ID_AAC:
                    *elements = wn_pipeline_aac;
                    *element_count = sizeof(wn_pipeline_aac) / sizeof(wn_pipeline_aac[0]);
                    break;
                case AV_PROCESSOR_FORMAT_ID_PCM:
                default:
                    *elements = wn_pipeline_pcm;
                    *element_count = sizeof(wn_pipeline_pcm) / sizeof(wn_pipeline_pcm[0]);
                    break;
            }
            *input_name = "ai_wn";
            *output_name = (*elements)[*element_count - 1];
            break;
        }
        case AUDIO_RECORDER_FRONTEND_BYPASS:
        default:
        {
            static const char *pipeline_pcm[] = {"aud_rate_cvt", "aud_ch_cvt", "aud_bit_cvt", "aud_enc"};
            *elements = pipeline_pcm;
            *element_count = sizeof(pipeline_pcm) / sizeof(pipeline_pcm[0]);
            *input_name = (*elements)[0];
            *output_name = (*elements)[*element_count - 1];
            break;
        }
    }
}

static esp_err_t recorder_setup_pipeline_ports(audio_recorder_handle_t rec, const char *input_name, const char *output_name)
{
    esp_gmf_port_handle_t outport = NEW_ESP_GMF_PORT_OUT_BYTE(
        recorder_outport_acquire_write,
        recorder_outport_release_write,
        NULL, rec, AUDIO_BUFFER_SIZE, portMAX_DELAY);

    esp_err_t ret = esp_gmf_pipeline_reg_el_port(rec->pipe, output_name, ESP_GMF_IO_DIR_WRITER, outport);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to register output port");

    esp_gmf_port_handle_t inport = NEW_ESP_GMF_PORT_IN_BYTE(
        recorder_inport_acquire_read,
        recorder_inport_release_read,
        NULL, rec, AUDIO_BUFFER_SIZE, portMAX_DELAY);

    ret = esp_gmf_pipeline_reg_el_port(rec->pipe, input_name, ESP_GMF_IO_DIR_READER, inport);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to register input port");

    return ESP_OK;
}

static esp_err_t recorder_setup_task_and_run(audio_recorder_handle_t rec)
{
    esp_gmf_task_cfg_t cfg = {0};
    audio_fill_gmf_task_cfg(&cfg, &rec->config.recorder_task_config,
                            rec->config.encoder_cfg.format == AV_PROCESSOR_FORMAT_ID_OPUS,
                            "audio_recorder_task", "Recorder");

    esp_err_t ret = esp_gmf_task_init(&cfg, &rec->task);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to create recorder task");
        return ESP_FAIL;
    }
    esp_gmf_pipeline_bind_task(rec->pipe, rec->task);
    esp_gmf_pipeline_loading_jobs(rec->pipe);
    esp_gmf_pipeline_set_event(rec->pipe, recorder_pipeline_event, NULL);
    esp_gmf_task_set_timeout(rec->task, 8000);
    ret = esp_gmf_pipeline_run(rec->pipe);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to run recorder pipeline");

    return ESP_OK;
}

static void recorder_cleanup_on_error(audio_recorder_handle_t rec)
{
    if (rec->pipe) {
        esp_gmf_pipeline_stop(rec->pipe);
        SAFE_CLEANUP(rec->pipe, esp_gmf_pipeline_destroy);
    }
    SAFE_CLEANUP(rec->task, esp_gmf_task_deinit);
    SAFE_CLEANUP(rec->fifo, esp_gmf_fifo_destroy);
#if AV_PROCESSOR_SUPPORT_AFE
    SAFE_CLEANUP(rec->afe_cfg, afe_config_free);
    if (rec->afe_manager) {
        ESP_LOGW(TAG, "AFE manager destroy");
        SAFE_CLEANUP(rec->afe_manager, esp_gmf_afe_manager_destroy);
    }
#endif  /* AV_PROCESSOR_SUPPORT_AFE */
    SAFE_CLEANUP(rec->models, esp_srmodel_deinit);
    rec->frontend = AUDIO_RECORDER_FRONTEND_BYPASS;
}

static esp_err_t recorder_configure_all_encoders(audio_recorder_handle_t rec)
{
    if (!rec->pipe) {
        ESP_LOGE(TAG, "Pipeline not initialized for encoder configuration");
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t ret = ESP_OK;
    const av_processor_encoder_config_t *encoder_cfg = &rec->config.encoder_cfg;
    const av_processor_audio_info_t *rec_io_info = audio_get_rec_io_info();
    esp_gmf_element_handle_t enc_el = NULL;
    esp_gmf_pipeline_get_el_by_name(rec->pipe, "aud_enc", &enc_el);
    if (!enc_el) {
        ESP_LOGE(TAG, "Failed to get encoder element");
        return ESP_FAIL;
    }
    esp_gmf_info_sound_t info = {0};
    bool processed_pcm = recorder_frontend_uses_processed_pcm(rec->frontend);
    switch (encoder_cfg->format) {
        case AV_PROCESSOR_FORMAT_ID_G711A:
        case AV_PROCESSOR_FORMAT_ID_G711U:
            ESP_LOGI(TAG, "Configuring G711 encoder");
            if (encoder_cfg->params.g711.audio_info.channels != 1 || encoder_cfg->params.g711.audio_info.sample_rate != 8000) {
                ESP_LOGW(TAG, "G711 encoder only supports 1 channel and 8000 sample rate, using default config");
            }
            esp_g711_enc_config_t g711_enc_cfg = ESP_G711_ENC_CONFIG_DEFAULT();
            g711_enc_cfg.channel = encoder_cfg->params.g711.audio_info.channels;
            g711_enc_cfg.sample_rate = encoder_cfg->params.g711.audio_info.sample_rate;
            g711_enc_cfg.frame_duration = encoder_cfg->params.g711.audio_info.frame_duration;
            esp_audio_enc_config_t g711_cfg = {
                .type = encoder_cfg->format == AV_PROCESSOR_FORMAT_ID_G711A ? ESP_AUDIO_TYPE_G711A : ESP_AUDIO_TYPE_G711U,
                .cfg_sz = sizeof(esp_g711_enc_config_t),
                .cfg = &g711_enc_cfg,
            };
            ret = esp_gmf_audio_enc_reconfig(enc_el, &g711_cfg);
            ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to configure G711 encoder");
            if (processed_pcm || rec_io_info->sample_rate != 8000) {
                ret = av_processor_pipeline_set_dest_rate_if_present(rec->pipe, "aud_rate_cvt", 8000);
                ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to set G711 rate converter destination rate");
            }
            if (!processed_pcm && rec_io_info->channels != 1) {
                ret = av_processor_pipeline_set_dest_channel_if_present(rec->pipe, "aud_ch_cvt", 1);
                ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to set G711 channel converter channels");
            }
            if (!processed_pcm && rec_io_info->sample_bits != 16) {
                ret = av_processor_pipeline_set_dest_bits_if_present(rec->pipe, "aud_bit_cvt", 16);
                ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to set G711 bit converter bits");
            }
            esp_gmf_info_sound_t req_info = processed_pcm ? (esp_gmf_info_sound_t) {
                .sample_rates = 16000,
                .channels = 1,
                .bits = 16,
            } : (esp_gmf_info_sound_t) {
                .sample_rates = rec_io_info->sample_rate,
                .channels = rec_io_info->channels,
                .bits = rec_io_info->sample_bits,
            };
            ret = esp_gmf_pipeline_report_info(rec->pipe, ESP_GMF_INFO_SOUND, &req_info, sizeof(req_info));
            ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to report sound info for G711 encoder");
            break;

        case AV_PROCESSOR_FORMAT_ID_OPUS:
            ESP_LOGI(TAG, "Configuring OPUS encoder");
            esp_opus_enc_config_t opus_enc_cfg = ESP_OPUS_ENC_CONFIG_DEFAULT();
            opus_enc_cfg.channel = encoder_cfg->params.opus.audio_info.channels;
            opus_enc_cfg.sample_rate = encoder_cfg->params.opus.audio_info.sample_rate;
            opus_enc_cfg.frame_duration = convert_opus_enc_frame_duration(encoder_cfg->params.opus.audio_info.frame_duration);
            opus_enc_cfg.enable_vbr = encoder_cfg->params.opus.enable_vbr;
            opus_enc_cfg.bitrate = encoder_cfg->params.opus.bitrate;
            esp_audio_enc_config_t opus_cfg = {
                .type = ESP_AUDIO_TYPE_OPUS,
                .cfg_sz = sizeof(esp_opus_enc_config_t),
                .cfg = &opus_enc_cfg,
            };
            ret = esp_gmf_audio_enc_reconfig(enc_el, &opus_cfg);
            ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to configure OPUS encoder");

            if (!processed_pcm && rec_io_info->sample_rate != encoder_cfg->params.opus.audio_info.sample_rate) {
                ret = av_processor_pipeline_set_dest_rate_if_present(rec->pipe, "aud_rate_cvt",
                                                        encoder_cfg->params.opus.audio_info.sample_rate);
                ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to set OPUS rate converter destination rate");
            }
            if (!processed_pcm && rec_io_info->channels != encoder_cfg->params.opus.audio_info.channels) {
                ret = av_processor_pipeline_set_dest_channel_if_present(rec->pipe, "aud_ch_cvt",
                                                           encoder_cfg->params.opus.audio_info.channels);
                ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to set OPUS channel converter channels");
            }
            if (!processed_pcm && rec_io_info->sample_bits != encoder_cfg->params.opus.audio_info.sample_bits) {
                ret = av_processor_pipeline_set_dest_bits_if_present(rec->pipe, "aud_bit_cvt",
                                                        encoder_cfg->params.opus.audio_info.sample_bits);
                ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to set OPUS bit converter bits");
            }
            info.sample_rates = processed_pcm ? 16000 : rec_io_info->sample_rate;
            info.channels = processed_pcm ? 1 : rec_io_info->channels;
            info.bits = processed_pcm ? 16 : rec_io_info->sample_bits;
            info.format_id = ESP_AUDIO_TYPE_OPUS;
            ret = esp_gmf_pipeline_report_info(rec->pipe, ESP_GMF_INFO_SOUND, &info, sizeof(info));
            ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to report sound info for OPUS encoder");
            break;
        case AV_PROCESSOR_FORMAT_ID_PCM:
        default:
            ESP_LOGI(TAG, "Configuring PCM encoder");
            ret = av_processor_pipeline_set_dest_rate_if_present(rec->pipe, "aud_rate_cvt",
                                                    encoder_cfg->params.pcm.audio_info.sample_rate);
            ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to set PCM rate converter destination rate");
            ret = av_processor_pipeline_set_dest_channel_if_present(rec->pipe, "aud_ch_cvt",
                                                       encoder_cfg->params.pcm.audio_info.channels);
            ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to set PCM channel converter channels");
            ret = av_processor_pipeline_set_dest_bits_if_present(rec->pipe, "aud_bit_cvt",
                                                    encoder_cfg->params.pcm.audio_info.sample_bits);
            ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to set PCM bit converter bits");
            esp_pcm_enc_config_t pcm_enc_cfg = ESP_PCM_ENC_CONFIG_DEFAULT();
            pcm_enc_cfg.sample_rate = encoder_cfg->params.pcm.audio_info.sample_rate;
            pcm_enc_cfg.channel = encoder_cfg->params.pcm.audio_info.channels;
            pcm_enc_cfg.bits_per_sample = encoder_cfg->params.pcm.audio_info.sample_bits;
            pcm_enc_cfg.frame_duration = encoder_cfg->params.pcm.audio_info.frame_duration;

            esp_audio_enc_config_t enc_cfg = {
                .type = ESP_AUDIO_TYPE_PCM,
                .cfg_sz = sizeof(esp_pcm_enc_config_t),
                .cfg = &pcm_enc_cfg,
            };
            ret = esp_gmf_audio_enc_reconfig(enc_el, &enc_cfg);
            ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to configure PCM encoder");

            info.sample_rates = processed_pcm ? 16000 : rec_io_info->sample_rate;
            info.channels = processed_pcm ? 1 : rec_io_info->channels;
            info.bits = processed_pcm ? 16 : rec_io_info->sample_bits;
            ret = esp_gmf_pipeline_report_info(rec->pipe, ESP_GMF_INFO_SOUND, &info, sizeof(info));
            ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to report sound info for PCM encoder");
            break;
    }

    ESP_LOGI(TAG, "All encoders configured successfully");
    return ESP_OK;
}

static int feeder_outport_acquire_write(void *handle, esp_gmf_payload_t *load, uint32_t wanted_size, int block_ticks)
{
    return wanted_size;
}

static int feeder_outport_release_write(void *handle, esp_gmf_payload_t *blk, int block_ticks)
{
    audio_feeder_handle_t feeder = (audio_feeder_handle_t)handle;
    if (blk->valid_size == 0) {
        return ESP_GMF_IO_OK;
    }
    if (!audio_policy_can_feeder_output(feeder)) {
        if (feeder->drain_in_progress) {
            feeder->drain_error = true;
        }
        ESP_LOGD(TAG, "Feeder lost audio policy focus, skip write");
        return blk->valid_size;
    }
    if (audio_manager.enable_mixer) {
        if (audio_manager.mixer_feeder != feeder) {
            ESP_LOGD(TAG, "Feeder handle is not bound to mixer, skip write");
            return blk->valid_size;
        }
        esp_audio_render_stream_write(audio_manager.stream[AUDIO_RENDER_STREAM_FEEDER], blk->buf, blk->valid_size);
    } else {
        esp_err_t ret = audio_manager_write_output(blk->buf, blk->valid_size);
        if (ret != ESP_OK) {
            return ESP_FAIL;
        }
    }
    feeder_mark_output(feeder);
    return blk->valid_size;
}

static int feeder_inport_acquire_read(void *handle, esp_gmf_payload_t *blk, uint32_t wanted_size, int block_ticks)
{
    audio_feeder_handle_t fd = (audio_feeder_handle_t)handle;
    esp_gmf_data_bus_block_t _blk = {0};
    if (fd->config.decoder_cfg.format == AV_PROCESSOR_FORMAT_ID_PCM) {
        _blk.buf = blk->buf;
        _blk.buf_length = blk->buf_length;
        int ret = esp_gmf_db_acquire_read(fd->fifo, &_blk, wanted_size, block_ticks);
        if (ret < 0) {
            if (ret == ESP_GMF_IO_ABORT) {
                ESP_LOGW(TAG, "Fifo acquire read aborted, normal operation");
                return ret;
            } else if (ret == ESP_GMF_IO_TIMEOUT) {
                feeder_check_no_output(fd);
                return ret;
            } else {
                ESP_LOGE(TAG, "Fifo acquire read failed (0x%x)", ret);
            }
            return ESP_FAIL;
        }
        if (_blk.valid_size > 0) {
            memcpy(blk->buf, _blk.buf, _blk.valid_size);
        }
        blk->valid_size = _blk.valid_size;
        blk->is_done = _blk.is_last;
        esp_gmf_db_release_read(fd->fifo, &_blk, block_ticks);
        blk->valid_size = _blk.valid_size;
        blk->is_done = _blk.is_last;
    } else {
        int ret = esp_gmf_db_acquire_read(fd->fifo, &_blk, wanted_size,
                                          block_ticks);
        if (ret < 0) {
            if (ret == ESP_GMF_IO_ABORT) {
                ESP_LOGW(TAG, "Fifo acquire read aborted, normal operation");
                return ret;
            } else if (ret == ESP_GMF_IO_TIMEOUT) {
                feeder_check_no_output(fd);
                return ret;
            } else {
                ESP_LOGE(TAG, "Fifo acquire read failed (0x%x)", ret);
            }
            return ESP_FAIL;
        }
        if (_blk.valid_size > 0) {
            memcpy(blk->buf, _blk.buf, _blk.valid_size);
        }
        blk->valid_size = _blk.valid_size;
        blk->is_done = _blk.is_last;
        esp_gmf_db_release_read(fd->fifo, &_blk, block_ticks);
    }
    return ESP_GMF_ERR_OK;
}

static int feeder_inport_release_read(void *handle, esp_gmf_payload_t *blk, int block_ticks)
{
    return blk->valid_size;
}

static esp_err_t feeder_configure_all_decoders(audio_feeder_handle_t fd)
{
    esp_gmf_element_handle_t dec_el = NULL;
    esp_gmf_pipeline_get_el_by_name(fd->pipe, "aud_dec", &dec_el);
    if (!dec_el) {
        ESP_LOGE(TAG, "Failed to get decoder element");
        return ESP_FAIL;
    }
    esp_err_t ret = ESP_OK;
    const av_processor_decoder_config_t *decoder_cfg = &fd->config.decoder_cfg;
    const av_processor_audio_info_t *play_io_info = audio_get_play_io_info();
    esp_gmf_info_sound_t info = {0};
    switch (decoder_cfg->format) {
        case AV_PROCESSOR_FORMAT_ID_PCM:
            ESP_LOGI(TAG, "Configuring PCM decoder");
            info.sample_rates = decoder_cfg->params.pcm.audio_info.sample_rate;
            info.channels = decoder_cfg->params.pcm.audio_info.channels;
            info.bits = decoder_cfg->params.pcm.audio_info.sample_bits;
            info.format_id = ESP_AUDIO_SIMPLE_DEC_TYPE_PCM;
            ret = esp_gmf_audio_dec_reconfig_by_sound_info(dec_el, &info);
            ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to configure PCM decoder");
            break;

        case AV_PROCESSOR_FORMAT_ID_OPUS:
            ESP_LOGI(TAG, "Configuring OPUS decoder");
            esp_opus_dec_cfg_t opus_dec_cfg = ESP_OPUS_DEC_CONFIG_DEFAULT();
            opus_dec_cfg.frame_duration = convert_opus_dec_frame_duration(decoder_cfg->params.opus.audio_info.frame_duration);
            opus_dec_cfg.channel = decoder_cfg->params.opus.audio_info.channels;
            opus_dec_cfg.sample_rate = decoder_cfg->params.opus.audio_info.sample_rate;

            esp_audio_simple_dec_cfg_t dec_cfg = {
                .dec_type = ESP_AUDIO_TYPE_OPUS,
                .dec_cfg = &opus_dec_cfg,
                .cfg_size = sizeof(esp_opus_dec_cfg_t),
            };
            ret = esp_gmf_audio_dec_reconfig(dec_el, &dec_cfg);
            ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to configure OPUS decoder");

            info.sample_rates = decoder_cfg->params.opus.audio_info.sample_rate;
            info.channels = decoder_cfg->params.opus.audio_info.channels;
            info.bits = 16;
            info.format_id = ESP_FOURCC_OPUS;
            break;

        case AV_PROCESSOR_FORMAT_ID_G711A:
            ESP_LOGI(TAG, "Configuring G711A decoder");
            info.sample_rates = 8000;
            info.channels = 1;
            info.bits = 16;
            info.format_id = ESP_AUDIO_SIMPLE_DEC_TYPE_G711A;
            ret = esp_gmf_audio_dec_reconfig_by_sound_info(dec_el, &info);
            ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to configure G711A decoder");
            break;

        case AV_PROCESSOR_FORMAT_ID_G711U:
            ESP_LOGI(TAG, "Configuring G711U decoder");
            info.sample_rates = 8000;
            info.channels = 1;
            info.bits = 16;
            info.format_id = ESP_AUDIO_SIMPLE_DEC_TYPE_G711U;
            ret = esp_gmf_audio_dec_reconfig_by_sound_info(dec_el, &info);
            ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to configure G711U decoder");
            break;

        case AV_PROCESSOR_FORMAT_ID_AAC:  // TODO
            ESP_LOGI(TAG, "Configuring AAC decoder");
            info.sample_rates = 16000;
            info.channels = 1;
            info.bits = 16;
            info.format_id = ESP_AUDIO_SIMPLE_DEC_TYPE_AAC;
            ret = esp_gmf_audio_dec_reconfig_by_sound_info(dec_el, &info);
            ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to configure AAC decoder");
            break;

        case AV_PROCESSOR_FORMAT_ID_MP3:
            ESP_LOGI(TAG, "Configuring MP3 decoder");
            info.sample_rates = 16000;
            info.channels = 1;
            info.bits = 16;
            info.format_id = ESP_AUDIO_SIMPLE_DEC_TYPE_MP3;
            ret = esp_gmf_audio_dec_reconfig_by_sound_info(dec_el, &info);
            ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to configure MP3 decoder");
            break;

        default:
            ESP_LOGE(TAG, "Unsupported decoder format: " AV_PROCESSOR_FOURCC_FMT, AV_PROCESSOR_FOURCC_ARGS(decoder_cfg->format));
            return ESP_ERR_NOT_SUPPORTED;
    }

    esp_gmf_pipeline_report_info(fd->pipe, ESP_GMF_INFO_SOUND, &info, sizeof(info));

    ret = av_processor_pipeline_set_dest_rate_if_present(fd->pipe, "aud_rate_cvt", play_io_info->sample_rate);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to set feeder rate converter destination rate");
    ret = av_processor_pipeline_set_dest_channel_if_present(fd->pipe, "aud_ch_cvt", play_io_info->channels);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to set feeder channel converter channels");
    ret = av_processor_pipeline_set_dest_bits_if_present(fd->pipe, "aud_bit_cvt", play_io_info->sample_bits);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to set feeder bit converter bits");
    ESP_LOGI(TAG, "All decoders configured successfully");
    return ESP_OK;
}

static esp_err_t feeder_setup_pipeline_ports(audio_feeder_handle_t fd)
{
    esp_gmf_port_handle_t inport = NEW_ESP_GMF_PORT_IN_BYTE(
        feeder_inport_acquire_read,
        feeder_inport_release_read,
        NULL, fd, AUDIO_BUFFER_SIZE, portMAX_DELAY);

    esp_err_t ret = esp_gmf_pipeline_reg_el_port(fd->pipe, "aud_dec", ESP_GMF_IO_DIR_READER, inport);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to register feeder input port");

    esp_gmf_port_handle_t outport = NEW_ESP_GMF_PORT_OUT_BYTE(
        feeder_outport_acquire_write,
        feeder_outport_release_write,
        NULL, fd, AUDIO_BUFFER_SIZE, portMAX_DELAY);

    ret = esp_gmf_pipeline_reg_el_port(fd->pipe, "aud_rate_cvt", ESP_GMF_IO_DIR_WRITER, outport);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to register feeder output port");

    return ESP_OK;
}

static void feeder_cleanup_on_error(audio_feeder_handle_t fd)
{
    SAFE_CLEANUP(fd->pipe, esp_gmf_pipeline_destroy);
    SAFE_CLEANUP(fd->task, esp_gmf_task_deinit);
    SAFE_CLEANUP(fd->fifo, esp_gmf_db_deinit);
    if (fd->feed_lock) {
        vSemaphoreDelete(fd->feed_lock);
        fd->feed_lock = NULL;
    }
    if (fd->event_group) {
        vEventGroupDelete(fd->event_group);
        fd->event_group = NULL;
    }
}

static esp_err_t audio_player_release_resources(esp_asp_handle_t *player, esp_gmf_pool_handle_t *pool, const char *module_name)
{
    if (player && *player) {
        esp_err_t err = esp_audio_simple_player_destroy(*player);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to destroy %s player", module_name);
            return ESP_FAIL;
        }
        *player = NULL;
    }
    if (pool && *pool) {
        av_audio_playback_pool_deinit(*pool);
        *pool = NULL;
    }
    return ESP_OK;
}

static void audio_fill_gmf_task_cfg(esp_gmf_task_cfg_t *cfg, const audio_task_config_t *task_cfg,
                                    bool requires_large_stack, const char *task_name, const char *module_name)
{
    esp_gmf_task_cfg_t default_cfg = DEFAULT_ESP_GMF_TASK_CONFIG();
    *cfg = default_cfg;
    if (task_cfg->task_stack > 0) {
        cfg->thread.stack = task_cfg->task_stack;
    } else {
        cfg->thread.stack = AUDIO_OPUS_PIP_TASK_STACK_SIZE;
    }
    if (requires_large_stack && cfg->thread.stack < AUDIO_OPUS_PIP_TASK_STACK_SIZE) {
        ESP_LOGW(TAG, "%s OPUS pipeline requires larger stack size, using default 40k stack", module_name);
        cfg->thread.stack = AUDIO_OPUS_PIP_TASK_STACK_SIZE;
    }
    cfg->thread.prio = task_cfg->task_prio;
    cfg->thread.core = task_cfg->task_core;
    cfg->thread.stack_in_ext = task_cfg->task_stack_in_ext;
    cfg->name = task_name;
}

esp_err_t audio_manager_init(audio_manager_config_t *config)
{
    ESP_LOGI(TAG, "Initializing audio manager...");
    if (config == NULL) {
        ESP_LOGE(TAG, "Invalid configuration");
        return ESP_FAIL;
    }
    audio_manager.config = *config;

#if CONFIG_AUDIO_PROCESSOR_IMPL_GMF
    esp_err_t media_ret = media_lib_add_default_adapter();
    if (media_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to add media lib default adapter: %s", esp_err_to_name(media_ret));
        return media_ret;
    }
#endif

    esp_audio_dec_register_default();
    esp_audio_simple_dec_register_default();
    esp_audio_enc_register_default();

    memset(audio_manager.players, 0, sizeof(audio_manager.players));
    memset(audio_manager.feeders, 0, sizeof(audio_manager.feeders));
    audio_manager.mixer_playback = NULL;
    audio_manager.mixer_feeder = NULL;
    audio_manager.enable_mixer = false;
    ESP_LOGI(TAG, "Audio manager initialized successfully");
    return ESP_OK;
}

esp_err_t audio_manager_deinit(void)
{
    ESP_LOGI(TAG, "Deinitializing audio manager...");
    esp_audio_dec_unregister_default();
    esp_audio_simple_dec_unregister_default();
    esp_audio_enc_unregister_default();
    ESP_LOGI(TAG, "Audio manager deinitialized successfully");
    return ESP_OK;
}

static esp_err_t audio_play_internal(audio_play_handle_t player, const char *url, bool block_until_done)
{
    if (!player || !url) {
        ESP_LOGE(TAG, "Invalid parameters for audio play");
        return ESP_FAIL;
    }
    if (player->state == AUDIO_RUN_STATE_CLOSED) {
        ESP_LOGE(TAG, "Cannot play - not opened");
        return ESP_FAIL;
    }
    if (player->state == AUDIO_RUN_STATE_PLAYING) {
        ESP_LOGW(TAG, "Audio playback is already playing, stopping current playback");
        esp_audio_simple_player_stop(player->player);
    }
    player->state = AUDIO_RUN_STATE_PLAYING;
    player->policy_paused = false;
    player->policy_order = audio_policy_next_order();
    audio_policy_pause_lower_priority_players(player);
#if CONFIG_AUDIO_HLS_ENABLE
    player->hls_last_format = 0;
#endif  /* CONFIG_AUDIO_HLS_ENABLE */
    ESP_LOGI(TAG, "Starting playback: %s, state:%d, priority:%d", url, player->state, player->config.priority);
    esp_err_t err = block_until_done ? esp_audio_simple_player_run_to_end(player->player, url, NULL) :
                                       esp_audio_simple_player_run(player->player, url, NULL);
    ESP_GMF_RET_ON_NOT_OK(TAG, err, {player->state = AUDIO_RUN_STATE_IDLE; return ESP_FAIL;},
                          "Failed to start audio play");
    if (block_until_done) {
        player->state = AUDIO_RUN_STATE_IDLE;
        player->policy_paused = false;
        audio_policy_resume_paused_players();
    }
    return ESP_OK;
}

esp_err_t audio_playback_open(audio_play_config_t *config, audio_play_handle_t *handle)
{
    if (config == NULL || handle == NULL) {
        ESP_LOGE(TAG, "Invalid configuration");
        return ESP_FAIL;
    }
    *handle = NULL;
    esp_err_t ret = av_processor_audio_info_validate(audio_get_play_io_info(), "play");
    if (ret != ESP_OK) {
        return ret;
    }

    audio_play_handle_t player = calloc(1, sizeof(struct audio_play_s));
    if (player == NULL) {
        ESP_LOGE(TAG, "Failed to allocate audio playback handle");
        return ESP_ERR_NO_MEM;
    }
    player->state = AUDIO_RUN_STATE_CLOSED;
    player->config = *config;

    esp_err_t err = av_audio_playback_pool_init(&player->pool);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to init audio playback pool");
        free(player);
        return ESP_FAIL;
    }
    esp_asp_cfg_t cfg = {
        .in.cb = NULL,
        .in.user_ctx = NULL,
        .out.cb = audio_play_out_data_callback,
        .out.user_ctx = player,
        .task_prio = player->config.task_config.task_prio,
        .task_stack = player->config.task_config.task_stack,
        .task_core = player->config.task_config.task_core,
        .task_stack_in_ext = player->config.task_config.task_stack_in_ext,
        .prev = audio_play_configure_output_pipeline,
        .prev_ctx = player,
    };
    err = esp_audio_simple_player_new(&cfg, &player->player);
    if (err != ESP_OK || !player->player) {
        ESP_LOGE(TAG, "Failed to create audio playback player");
        (void)audio_player_release_resources(&player->player, &player->pool, "audio player");
        free(player);
        return ESP_FAIL;
    }
    err = esp_audio_simple_player_set_event(player->player, audio_play_event_callback, player);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to set playback event callback");
        (void)audio_player_release_resources(&player->player, &player->pool, "audio player");
        free(player);
        return ESP_FAIL;
    }
#if CONFIG_AUDIO_HLS_ENABLE
    err = audio_play_register_hls_io(player);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to register HLS IO for playback");
        (void)audio_player_release_resources(&player->player, &player->pool, "audio player");
        free(player);
        return ESP_FAIL;
    }
#endif  /* CONFIG_AUDIO_HLS_ENABLE */
    player->state = AUDIO_RUN_STATE_IDLE;
    if (!audio_manager_register_player(player)) {
        (void)audio_player_release_resources(&player->player, &player->pool, "audio player");
        free(player);
        return ESP_ERR_NO_MEM;
    }
    audio_simple_player_introspect_t *simple_player = (audio_simple_player_introspect_t *)player->player;
    if (simple_player && simple_player->work_task) {
        (void)esp_gmf_obj_set_tag((esp_gmf_obj_handle_t)simple_player->work_task, audio_player_task_name(player));
    }
    *handle = player;
    ESP_LOGI(TAG, "Audio playback opened successfully");
    return ESP_OK;
}

esp_err_t audio_playback_close(audio_play_handle_t player)
{
    if (!player) {
        ESP_LOGW(TAG, "Audio play handle is NULL");
        return ESP_OK;
    }
    if (player->state == AUDIO_RUN_STATE_CLOSED) {
        ESP_LOGW(TAG, "Audio playback is already closed");
        free(player);
        return ESP_OK;
    }
    ESP_LOGI(TAG, "Closing audio playback...");
    if (player->state == AUDIO_RUN_STATE_PLAYING) {
        esp_audio_simple_player_stop(player->player);
    }
    ESP_GMF_RET_ON_NOT_OK(TAG,
                          audio_player_release_resources(&player->player, &player->pool, "audio player"),
                          {return ESP_FAIL;}, "Failed to release audio player resources");
    audio_manager_unregister_player(player);
    free(player);
    audio_policy_resume_paused_players();
    ESP_LOGI(TAG, "Audio playback closed successfully");
    return ESP_OK;
}

esp_err_t audio_playback_play(audio_play_handle_t player, const char *url)
{
    bool block_until_done = player && player->config.block_until_done;
    return audio_play_internal(player, url, block_until_done);
}

esp_err_t audio_playback_pause(audio_play_handle_t player)
{
    if (!player || player->state == AUDIO_RUN_STATE_CLOSED) {
        ESP_LOGE(TAG, "Cannot pause player - not opened");
        return ESP_FAIL;
    }
    if (player->state == AUDIO_RUN_STATE_PAUSED) {
        ESP_LOGW(TAG, "Audio player is already paused");
        return ESP_OK;
    }
    if (player->state != AUDIO_RUN_STATE_PLAYING) {
        ESP_LOGE(TAG, "Cannot pause player - current state: %d", player->state);
        return ESP_FAIL;
    }
    esp_err_t err = esp_audio_simple_player_pause(player->player);
    ESP_GMF_RET_ON_NOT_OK(TAG, err, {return ESP_FAIL;}, "Failed to pause player");
    player->state = AUDIO_RUN_STATE_PAUSED;
    player->policy_paused = false;
    return ESP_OK;
}

esp_err_t audio_playback_resume(audio_play_handle_t player)
{
    if (!player || player->state == AUDIO_RUN_STATE_CLOSED) {
        ESP_LOGE(TAG, "Cannot resume player - not opened");
        return ESP_FAIL;
    }
    if (player->state == AUDIO_RUN_STATE_PLAYING) {
        ESP_LOGW(TAG, "Audio player is already playing");
        return ESP_OK;
    }
    if (player->state != AUDIO_RUN_STATE_PAUSED) {
        ESP_LOGE(TAG, "Cannot resume player - current state: %d", player->state);
        return ESP_FAIL;
    }
    esp_err_t err = esp_audio_simple_player_resume(player->player);
    ESP_GMF_RET_ON_NOT_OK(TAG, err, {return ESP_FAIL;}, "Failed to resume player");
    player->state = AUDIO_RUN_STATE_PLAYING;
    player->policy_paused = false;
    return ESP_OK;
}

esp_err_t audio_playback_stop(audio_play_handle_t player)
{
    if (!player || player->state == AUDIO_RUN_STATE_CLOSED) {
        ESP_LOGE(TAG, "Cannot stop player - not opened");
        return ESP_FAIL;
    }
    if (player->state == AUDIO_RUN_STATE_IDLE) {
        ESP_LOGW(TAG, "Audio player is already idle");
        return ESP_OK;
    }
    esp_err_t err = esp_audio_simple_player_stop(player->player);
    ESP_GMF_RET_ON_NOT_OK(TAG, err, {return ESP_FAIL;}, "Failed to stop player");
    player->state = AUDIO_RUN_STATE_IDLE;
    player->policy_paused = false;
    audio_policy_resume_paused_players();
    return ESP_OK;
}

esp_err_t audio_recorder_open(audio_recorder_config_t *config, audio_recorder_handle_t *handle)
{
    ESP_LOGI(TAG, "Opening audio recorder...");

    if (config == NULL || handle == NULL) {
        ESP_LOGE(TAG, "Invalid configuration");
        return ESP_FAIL;
    }
    *handle = NULL;
    esp_err_t err = av_processor_audio_info_validate(audio_get_rec_io_info(), "record");
    ESP_GMF_RET_ON_NOT_OK(TAG, err, {return err;}, "Invalid recorder I/O audio info");

    audio_recorder_handle_t rec = calloc(1, sizeof(struct audio_recorder_s));
    if (rec == NULL) {
        ESP_LOGE(TAG, "Failed to allocate recorder handle");
        return ESP_ERR_NO_MEM;
    }
    rec->state = AUDIO_RUN_STATE_CLOSED;
    memcpy(&rec->config, config, sizeof(audio_recorder_config_t));

    err = esp_gmf_fifo_create(5, 1, &rec->fifo);
    if (err != ESP_GMF_ERR_OK) {
        ESP_LOGE(TAG, "Failed to create FIFO, err: %d", err);
        free(rec);
        return ESP_FAIL;
    }
    av_audio_recorder_pool_init(&rec->pool, &rec->config.encoder_cfg);
    ESP_GMF_POOL_SHOW_ITEMS(rec->pool);
    const char **elements;
    int element_count = 0;
    const char *input_name = NULL, *output_name = NULL;
    err = recorder_select_frontend(rec, &rec->frontend);
    ESP_GMF_RET_ON_NOT_OK(TAG, err, {goto cleanup_and_exit;}, "Failed to select recorder frontend");
    err = recorder_validate_frontend(rec->frontend);
    ESP_GMF_RET_ON_NOT_OK(TAG, err, {goto cleanup_and_exit;}, "Recorder frontend input format is not supported");
    ESP_LOGI(TAG, "Selected recorder frontend: %s", audio_recorder_frontend_to_str(rec->frontend));

    if (rec->frontend == AUDIO_RECORDER_FRONTEND_AFE) {
#if AV_PROCESSOR_SUPPORT_AFE
        err = recorder_setup_afe_config(rec);
        ESP_GMF_RET_ON_NOT_OK(TAG, err, {goto cleanup_and_exit;}, "Failed to setup AFE config");
#else
        err = ESP_ERR_NOT_SUPPORTED;
        ESP_GMF_RET_ON_NOT_OK(TAG, err, {goto cleanup_and_exit;}, "AFE frontend is not compiled in");
#endif  /* AV_PROCESSOR_SUPPORT_AFE */
    } else if (rec->frontend == AUDIO_RECORDER_FRONTEND_WN) {
        err = recorder_setup_wn_config(rec);
        ESP_GMF_RET_ON_NOT_OK(TAG, err, {goto cleanup_and_exit;}, "Failed to setup WN config");
    }

    recorder_get_pipeline_config(rec->frontend, &rec->config.encoder_cfg,
                                 &elements, &element_count, &input_name, &output_name);

    err = esp_gmf_pool_new_pipeline(rec->pool, NULL, elements, element_count, NULL, &rec->pipe);
    if (err != ESP_OK || rec->pipe == NULL) {
        ESP_LOGE(TAG, "Failed to create recorder pipeline: %02x", err);
        goto cleanup_and_exit;
    }
    err = recorder_configure_all_encoders(rec);
    ESP_GMF_RET_ON_NOT_OK(TAG, err, {goto cleanup_and_exit;}, "Failed to configure encoders");

    err = recorder_setup_pipeline_ports(rec, input_name, output_name);
    ESP_GMF_RET_ON_NOT_OK(TAG, err, {goto cleanup_and_exit;}, "Failed to setup pipeline ports");

    err = recorder_setup_task_and_run(rec);
    ESP_GMF_RET_ON_NOT_OK(TAG, err, {goto cleanup_and_exit;}, "Failed to setup task and run");

    rec->state = AUDIO_RUN_STATE_PLAYING;
    *handle = rec;

    ESP_LOGI(TAG, "Audio recorder opened successfully");
    return ESP_OK;

cleanup_and_exit:
    ESP_LOGE(TAG, "Failed to open audio recorder, cleaning up...");
    recorder_cleanup_on_error(rec);
    free(rec);
    return ESP_FAIL;
}

esp_err_t audio_recorder_pause(audio_recorder_handle_t rec)
{
    if (!rec || rec->state == AUDIO_RUN_STATE_CLOSED) {
        ESP_LOGE(TAG, "Cannot pause recorder - not opened");
        return ESP_FAIL;
    }
    if (rec->state == AUDIO_RUN_STATE_PAUSED) {
        ESP_LOGW(TAG, "Audio recorder is already paused");
        return ESP_OK;
    }
    ESP_LOGI(TAG, "Pausing audio recorder...");
    esp_err_t ret = esp_gmf_pipeline_pause(rec->pipe);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to pause recorder pipeline");
    rec->state = AUDIO_RUN_STATE_PAUSED;
    ESP_LOGI(TAG, "Audio recorder paused successfully");
    return ESP_OK;
}

esp_err_t audio_recorder_resume(audio_recorder_handle_t rec)
{
    if (!rec || rec->state == AUDIO_RUN_STATE_CLOSED) {
        ESP_LOGE(TAG, "Cannot resume recorder - not opened");
        return ESP_FAIL;
    }
    if (rec->state == AUDIO_RUN_STATE_PLAYING) {
        ESP_LOGW(TAG, "Audio recorder is already running");
        return ESP_OK;
    }
    ESP_LOGI(TAG, "Resuming audio recorder...");
    esp_err_t ret = esp_gmf_pipeline_resume(rec->pipe);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to resume recorder pipeline");
    rec->state = AUDIO_RUN_STATE_PLAYING;
    ESP_LOGI(TAG, "Audio recorder resumed successfully");
    return ESP_OK;
}

esp_err_t audio_recorder_get_afe_manager_handle(audio_recorder_handle_t rec, esp_gmf_afe_manager_handle_t *afe_manager_handle)
{
#if AV_PROCESSOR_SUPPORT_AFE
    if (!rec || !afe_manager_handle) {
        ESP_LOGE(TAG, "Invalid parameters for recorder get origin AFE handle");
        return ESP_FAIL;
    }
    if (rec->frontend != AUDIO_RECORDER_FRONTEND_AFE) {
        ESP_LOGE(TAG, "Current recorder frontend is %s, no AFE manager is available",
                 audio_recorder_frontend_to_str(rec->frontend));
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (!rec->afe_manager) {
        ESP_LOGE(TAG, "Audio recorder AFE manager not initialized");
        return ESP_FAIL;
    }
    *afe_manager_handle = rec->afe_manager;
    return ESP_OK;
#else
    ESP_LOGE(TAG, "Audio AFE is not compiled in");
    return ESP_FAIL;
#endif  /* AV_PROCESSOR_SUPPORT_AFE */
}

esp_err_t audio_recorder_get_afe_element_handle(audio_recorder_handle_t rec, esp_gmf_element_handle_t *afe_element_handle)
{
    if (!rec || !afe_element_handle) {
        ESP_LOGE(TAG, "Invalid parameters for recorder get AFE element handle");
        return ESP_FAIL;
    }
    if (rec->frontend != AUDIO_RECORDER_FRONTEND_AFE) {
        ESP_LOGE(TAG, "Current recorder frontend is %s, no AFE element is available",
                 audio_recorder_frontend_to_str(rec->frontend));
        return ESP_ERR_NOT_SUPPORTED;
    }
    esp_gmf_pipeline_get_el_by_name(rec->pipe, "ai_afe", afe_element_handle);
    if (!(*afe_element_handle)) {
        ESP_LOGE(TAG, "Failed to get AFE element handle");
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t audio_recorder_close(audio_recorder_handle_t rec)
{
    if (!rec) {
        ESP_LOGW(TAG, "Audio recorder handle is NULL");
        return ESP_OK;
    }
    if (rec->state == AUDIO_RUN_STATE_CLOSED) {
        ESP_LOGW(TAG, "Audio recorder is already closed");
        free(rec);
        return ESP_OK;
    }
    UBaseType_t basic_priority = uxTaskPriorityGet(NULL);
    vTaskPrioritySet(NULL, 23);
    vTaskDelay(pdMS_TO_TICKS(10));
    ESP_LOGI(TAG, "Closing audio recorder...");
    rec->state = AUDIO_RUN_STATE_CLOSED;
    if (rec->pipe) {
        if (rec->fifo) {
            esp_gmf_fifo_abort(rec->fifo);
        }
        esp_gmf_pipeline_stop(rec->pipe);
    }
    SAFE_CLEANUP(rec->pipe, esp_gmf_pipeline_destroy);
    SAFE_CLEANUP(rec->task, esp_gmf_task_deinit);
    SAFE_CLEANUP(rec->fifo, esp_gmf_fifo_destroy);
#if AV_PROCESSOR_SUPPORT_AFE
    SAFE_CLEANUP(rec->afe_cfg, afe_config_free);
    SAFE_CLEANUP(rec->afe_manager, esp_gmf_afe_manager_destroy);
#endif  /* AV_PROCESSOR_SUPPORT_AFE */
    SAFE_CLEANUP(rec->models, esp_srmodel_deinit);
    SAFE_CLEANUP(rec->pool, av_audio_recorder_pool_deinit);

    vTaskPrioritySet(NULL, basic_priority);

    free(rec);
    ESP_LOGI(TAG, "Audio recorder closed successfully");
    return ESP_OK;
}

esp_err_t audio_recorder_read_data(audio_recorder_handle_t rec, uint8_t *data, int data_size)
{
    if (!rec || !data || data_size <= 0) {
        ESP_LOGE(TAG, "Invalid parameters for recorder read");
        return ESP_FAIL;
    }
    if (rec->state == AUDIO_RUN_STATE_CLOSED || !rec->fifo) {
        ESP_LOGW(TAG, "Recorder not available for reading, state: %d, fifo: %p", rec->state, rec->fifo);
        return ESP_FAIL;
    }
    esp_gmf_data_bus_block_t blk = {0};
    int ret = esp_gmf_fifo_acquire_read(rec->fifo, &blk, data_size, portMAX_DELAY);
    if (ret < 0) {
        ESP_LOGE(TAG, "Failed to acquire read from recorder FIFO (%d)", ret);
        return ret;
    }
    int bytes_to_copy = blk.valid_size;
    if (bytes_to_copy > data_size) {
        ESP_LOGI(TAG, "Read data size is larger than expected, valid size: %d, expected: %d", bytes_to_copy, data_size);
        bytes_to_copy = data_size;
    }
    memcpy(data, blk.buf, bytes_to_copy);
    esp_gmf_fifo_release_read(rec->fifo, &blk, portMAX_DELAY);

#if CONFIG_MEDIA_DUMP_ENABLE && CONFIG_MEDIA_DUMP_AUDIO_AFTER_AEC
    media_dump_feed(NULL, (uint8_t *)blk.buf, blk.valid_size);
#endif  /* CONFIG_MEDIA_DUMP_ENABLE && CONFIG_MEDIA_DUMP_AUDIO_AFTER_AEC */
    return bytes_to_copy;
}

esp_err_t audio_feeder_feed_data(audio_feeder_handle_t fd, uint8_t *data, int data_size)
{
    if (!fd || !data || data_size <= 0) {
        ESP_LOGE(TAG, "Invalid parameters for feeder feed");
        return ESP_FAIL;
    }
    if (fd->state == AUDIO_RUN_STATE_CLOSED || !fd->fifo) {
        ESP_LOGW(TAG, "Feeder not available for feeding");
        return ESP_FAIL;
    }
    if (!fd->feed_lock || xSemaphoreTake(fd->feed_lock, portMAX_DELAY) != pdTRUE) {
        ESP_LOGE(TAG, "Failed to lock feeder for feed");
        return ESP_FAIL;
    }
    if (fd->drain_in_progress) {
        ESP_LOGW(TAG, "Feeder drain in progress, reject new data");
        xSemaphoreGive(fd->feed_lock);
        return ESP_ERR_INVALID_STATE;
    }
    if (!audio_policy_can_feeder_accept(fd)) {
        ESP_LOGD(TAG, "Feeder lost audio policy focus, drop %d bytes", data_size);
        xSemaphoreGive(fd->feed_lock);
        return ESP_OK;
    }
    esp_gmf_data_bus_block_t blk = {0};
    esp_err_t result = ESP_OK;

    if (fd->config.decoder_cfg.format == AV_PROCESSOR_FORMAT_ID_PCM) {
        int ret = esp_gmf_db_acquire_write(fd->fifo, &blk, data_size, portMAX_DELAY);
        if (ret < 0) {
            ESP_LOGE(TAG, "Failed to acquire write to feeder FIFO (0x%x)", ret);
            result = ESP_FAIL;
            goto out;
        }
        blk.buf = (uint8_t *)data;
        blk.valid_size = data_size;
        ret = esp_gmf_db_release_write(fd->fifo, &blk, portMAX_DELAY);
        ESP_GMF_RET_ON_NOT_OK(TAG, ret, {result = ESP_FAIL; goto out;}, "Failed to release write to feeder FIFO");
        feeder_mark_input(fd, blk.valid_size);
    } else {
        int ret = esp_gmf_db_acquire_write(fd->fifo, &blk, data_size, portMAX_DELAY);
        if (ret < 0) {
            ESP_LOGE(TAG, "Failed to acquire write to feeder FIFO (0x%x)", ret);
            result = ESP_FAIL;
            goto out;
        }
        int bytes_to_copy = (data_size < blk.buf_length) ? data_size : blk.buf_length;
        memcpy(blk.buf, data, bytes_to_copy);
        blk.valid_size = bytes_to_copy;

        ret = esp_gmf_db_release_write(fd->fifo, &blk, portMAX_DELAY);
        ESP_GMF_RET_ON_NOT_OK(TAG, ret, {result = ESP_FAIL; goto out;}, "Failed to release write to feeder FIFO");
        feeder_mark_input(fd, blk.valid_size);
    }
out:
    if (result == ESP_OK) {
        feeder_check_no_output(fd);
    }
    xSemaphoreGive(fd->feed_lock);
    return result;
}

esp_err_t audio_feeder_open(audio_feeder_config_t *config, audio_feeder_handle_t *handle)
{
    ESP_LOGI(TAG, "Opening audio feeder...");
    if (config == NULL || handle == NULL) {
        ESP_LOGE(TAG, "Invalid decoder configuration");
        return ESP_FAIL;
    }
    *handle = NULL;
    esp_err_t err = av_processor_audio_info_validate(audio_get_play_io_info(), "play");
    ESP_GMF_RET_ON_NOT_OK(TAG, err, {return err;}, "Invalid feeder output audio info");

    audio_feeder_handle_t fd = calloc(1, sizeof(struct audio_feeder_s));
    if (fd == NULL) {
        ESP_LOGE(TAG, "Failed to allocate feeder handle");
        return ESP_ERR_NO_MEM;
    }
    fd->state = AUDIO_RUN_STATE_CLOSED;
    memcpy(&fd->config, config, sizeof(audio_feeder_config_t));
    fd->event_group = xEventGroupCreate();
    if (fd->event_group == NULL) {
        ESP_LOGE(TAG, "Failed to create feeder event group");
        free(fd);
        return ESP_ERR_NO_MEM;
    }

    if (fd->config.decoder_cfg.format == AV_PROCESSOR_FORMAT_ID_PCM) {
        err = esp_gmf_db_new_ringbuf(1, AUDIO_RINGBUFFER_SIZE, &fd->fifo);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to create feeder ringbuffer");
            vEventGroupDelete(fd->event_group);
            free(fd);
            return ESP_FAIL;
        }
    } else {
        err = esp_gmf_db_new_fifo(AUDIO_FIFO_NUM, 1, &fd->fifo);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to create feeder FIFO");
            vEventGroupDelete(fd->event_group);
            free(fd);
            return ESP_FAIL;
        }
    }
    fd->feed_lock = xSemaphoreCreateMutex();
    if (fd->feed_lock == NULL) {
        ESP_LOGE(TAG, "Failed to create feeder feed lock");
        vEventGroupDelete(fd->event_group);
        esp_gmf_db_deinit(fd->fifo);
        free(fd);
        return ESP_ERR_NO_MEM;
    }
    const char *elements[] = {"aud_dec", "aud_ch_cvt", "aud_bit_cvt", "aud_rate_cvt"};
    av_audio_feeder_pool_init(&fd->pool, &fd->config.decoder_cfg);
    ESP_GMF_POOL_SHOW_ITEMS(fd->pool);
    err = esp_gmf_pool_new_pipeline(fd->pool, NULL, elements,
                                    sizeof(elements) / sizeof(char *), NULL, &fd->pipe);
    if (err != ESP_OK || !fd->pipe) {
        ESP_LOGE(TAG, "Failed to create feeder pipeline");
        goto cleanup_and_exit;
    }
    err = feeder_configure_all_decoders(fd);
    ESP_GMF_RET_ON_NOT_OK(TAG, err, {goto cleanup_and_exit;}, "Failed to configure decoders");

    err = feeder_setup_pipeline_ports(fd);
    ESP_GMF_RET_ON_NOT_OK(TAG, err, {goto cleanup_and_exit;}, "Failed to setup pipeline ports");
    esp_gmf_pipeline_set_event(fd->pipe, feeder_pipeline_event, fd);

    esp_gmf_task_cfg_t cfg = {0};
    audio_fill_gmf_task_cfg(&cfg, &fd->config.feeder_task_config,
                            fd->config.decoder_cfg.format == AV_PROCESSOR_FORMAT_ID_OPUS,
                            "audio_feeder_task", "Feeder");

    err = esp_gmf_task_init(&cfg, &fd->task);
    ESP_GMF_RET_ON_NOT_OK(TAG, err, {goto cleanup_and_exit;}, "Failed to create feeder task");

    esp_gmf_pipeline_bind_task(fd->pipe, fd->task);
    esp_gmf_pipeline_loading_jobs(fd->pipe);

    fd->state = AUDIO_RUN_STATE_IDLE;
    if (!audio_manager_register_feeder(fd)) {
        goto cleanup_and_exit;
    }
    *handle = fd;
    ESP_LOGI(TAG, "Audio feeder opened successfully");
    return ESP_OK;

cleanup_and_exit:
    ESP_LOGE(TAG, "Failed to open audio feeder, cleaning up...");
    feeder_cleanup_on_error(fd);
    free(fd);
    return ESP_FAIL;
}

esp_err_t audio_feeder_close(audio_feeder_handle_t fd)
{
    if (!fd) {
        ESP_LOGW(TAG, "Audio feeder handle is NULL");
        return ESP_OK;
    }
    if (fd->state == AUDIO_RUN_STATE_CLOSED) {
        ESP_LOGW(TAG, "Audio feeder is already closed");
        free(fd);
        return ESP_OK;
    }
    ESP_LOGI(TAG, "Closing audio feeder...");
    if (fd->state == AUDIO_RUN_STATE_PLAYING) {
        audio_feeder_stop(fd);
    }
    SAFE_CLEANUP(fd->pipe, esp_gmf_pipeline_destroy);
    SAFE_CLEANUP(fd->task, esp_gmf_task_deinit);
    SAFE_CLEANUP(fd->fifo, esp_gmf_db_deinit);
    SAFE_CLEANUP(fd->pool, av_audio_feeder_pool_deinit);
    if (fd->feed_lock) {
        vSemaphoreDelete(fd->feed_lock);
        fd->feed_lock = NULL;
    }
    if (fd->event_group) {
        vEventGroupDelete(fd->event_group);
        fd->event_group = NULL;
    }
    audio_manager_unregister_feeder(fd);
    free(fd);
    ESP_LOGI(TAG, "Audio feeder closed successfully");
    return ESP_OK;
}

esp_err_t audio_feeder_start(audio_feeder_handle_t fd)
{
    if (!fd || fd->state == AUDIO_RUN_STATE_CLOSED) {
        ESP_LOGE(TAG, "Cannot start feeder - not opened");
        return ESP_FAIL;
    }
    if (fd->state == AUDIO_RUN_STATE_PLAYING) {
        ESP_LOGW(TAG, "Audio feeder is already running");
        return ESP_OK;
    }
    esp_err_t ret = esp_gmf_pipeline_run(fd->pipe);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to start feeder pipeline");

    fd->state = AUDIO_RUN_STATE_PLAYING;
    fd->policy_order = audio_policy_next_order();
    fd->bytes_since_last_output = 0;
    fd->last_input_tick = xTaskGetTickCount();
    fd->last_output_tick = fd->last_input_tick;
    fd->no_output_reported = false;
    ESP_LOGI(TAG, "Audio feeder started successfully");
    return ESP_OK;
}

esp_err_t audio_feeder_stop(audio_feeder_handle_t fd)
{
    if (!fd || fd->state == AUDIO_RUN_STATE_CLOSED) {
        ESP_LOGE(TAG, "Cannot stop feeder - not opened");
        return ESP_FAIL;
    }
    if (fd->state == AUDIO_RUN_STATE_IDLE) {
        ESP_LOGW(TAG, "Audio feeder is already stopped");
        return ESP_OK;
    }
    if (fd->fifo) {
        esp_gmf_db_abort(fd->fifo);
    }
    ESP_LOGI(TAG, "Stopping audio feeder...");
    esp_err_t ret = esp_gmf_pipeline_stop(fd->pipe);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ESP_FAIL;}, "Failed to stop feeder pipeline");

    fd->state = AUDIO_RUN_STATE_IDLE;
    fd->drain_in_progress = false;
    fd->drain_error = false;
    fd->bytes_since_last_output = 0;
    fd->no_output_reported = false;
    ESP_LOGI(TAG, "Audio feeder stopped successfully");
    return ESP_OK;
}

esp_err_t audio_feeder_drain(audio_feeder_handle_t fd, uint32_t timeout_ms)
{
    if (!fd) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!fd->fifo || !fd->pipe || !fd->event_group || !fd->feed_lock) {
        ESP_LOGE(TAG, "Feeder is not running");
        return ESP_ERR_INVALID_STATE;
    }

    audio_deadline_t deadline = audio_deadline_make(timeout_ms);
    if (xSemaphoreTake(fd->feed_lock, audio_deadline_to_ticks(deadline)) != pdTRUE) {
        ESP_LOGE(TAG, "Feeder drain timeout waiting for feed lock");
        return ESP_ERR_TIMEOUT;
    }
    if (audio_deadline_expired(deadline)) {
        xSemaphoreGive(fd->feed_lock);
        return ESP_ERR_TIMEOUT;
    }
    if (fd->state != AUDIO_RUN_STATE_PLAYING) {
        xSemaphoreGive(fd->feed_lock);
        ESP_LOGE(TAG, "Feeder is not running");
        return ESP_ERR_INVALID_STATE;
    }
    if (fd->drain_in_progress) {
        ESP_LOGW(TAG, "Feeder drain already in progress");
        xSemaphoreGive(fd->feed_lock);
        return ESP_ERR_INVALID_STATE;
    }
    if (!audio_policy_can_feeder_output(fd)) {
        ESP_LOGW(TAG, "Cannot drain feeder without audio policy focus");
        xSemaphoreGive(fd->feed_lock);
        return ESP_ERR_INVALID_STATE;
    }
    if (audio_manager.config.play_io.drain_cb == NULL) {
        xSemaphoreGive(fd->feed_lock);
        ESP_LOGE(TAG, "Output drain callback is required for feeder drain");
        return ESP_ERR_NOT_SUPPORTED;
    }

    fd->drain_in_progress = true;
    fd->drain_error = false;
    if (!audio_policy_can_feeder_output(fd)) {
        ESP_LOGW(TAG, "Cannot drain feeder without audio policy focus");
        fd->drain_in_progress = false;
        xSemaphoreGive(fd->feed_lock);
        return ESP_ERR_INVALID_STATE;
    }
    EventBits_t bits = 0;
    esp_err_t ret = ESP_OK;

    xEventGroupClearBits(fd->event_group, AUDIO_FEEDER_PIPELINE_DONE_BIT | AUDIO_FEEDER_PIPELINE_ERR_BIT);
    ret = esp_gmf_db_done_write(fd->fifo);
    xSemaphoreGive(fd->feed_lock);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {ret = ESP_FAIL; goto recover;}, "Failed to mark feeder input done");

    bits = xEventGroupWaitBits(fd->event_group,
                               AUDIO_FEEDER_PIPELINE_DONE_BIT | AUDIO_FEEDER_PIPELINE_ERR_BIT,
                               pdTRUE, pdFALSE, audio_deadline_to_ticks(deadline));
    if (bits & AUDIO_FEEDER_PIPELINE_ERR_BIT) {
        ESP_LOGE(TAG, "Feeder pipeline entered error state during drain");
        ret = ESP_FAIL;
        goto recover;
    }
    if ((bits & AUDIO_FEEDER_PIPELINE_DONE_BIT) == 0) {
        ESP_LOGE(TAG, "Feeder pipeline drain timeout");
        ret = ESP_ERR_TIMEOUT;
        goto recover;
    }
    if (fd->drain_error) {
        ESP_LOGW(TAG, "Feeder drain interrupted by audio policy");
        ret = ESP_ERR_INVALID_STATE;
        feeder_notify_event(fd, AUDIO_FEEDER_EVENT_DRAIN_ABORTED, ret);
        goto recover;
    }

    ret = audio_wait_feeder_render_drain(deadline);
    if (ret != ESP_OK) {
        goto recover;
    }
    if (fd->drain_error || !audio_policy_can_feeder_output(fd)) {
        ESP_LOGW(TAG, "Feeder drain interrupted by audio policy");
        ret = ESP_ERR_INVALID_STATE;
        feeder_notify_event(fd, AUDIO_FEEDER_EVENT_DRAIN_ABORTED, ret);
        goto recover;
    }
    ret = audio_manager_drain_output(audio_deadline_remaining_ms(deadline));
    if (ret != ESP_OK) {
        goto recover;
    }

    ret = esp_gmf_pipeline_reset(fd->pipe);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {ret = ESP_FAIL; goto recover;}, "Failed to reset feeder pipeline");
    ret = esp_gmf_db_reset(fd->fifo);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {ret = ESP_FAIL; goto recover;}, "Failed to reset feeder input buffer");
    ret = esp_gmf_pipeline_loading_jobs(fd->pipe);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {ret = ESP_FAIL; goto recover;}, "Failed to reload feeder pipeline jobs");
    ret = esp_gmf_pipeline_run(fd->pipe);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {ret = ESP_FAIL; goto recover;}, "Failed to restart feeder pipeline");

    fd->state = AUDIO_RUN_STATE_PLAYING;
    fd->drain_in_progress = false;
    fd->drain_error = false;
    fd->bytes_since_last_output = 0;
    fd->last_input_tick = xTaskGetTickCount();
    fd->last_output_tick = fd->last_input_tick;
    fd->no_output_reported = false;
    return ret;

recover:
    if (fd->fifo) {
        esp_gmf_db_abort(fd->fifo);
    }
    esp_gmf_pipeline_stop(fd->pipe);
    esp_gmf_pipeline_reset(fd->pipe);
    esp_gmf_db_reset(fd->fifo);
    esp_gmf_pipeline_loading_jobs(fd->pipe);
    if (esp_gmf_pipeline_run(fd->pipe) != ESP_OK) {
        fd->state = AUDIO_RUN_STATE_IDLE;
    } else {
        fd->state = AUDIO_RUN_STATE_PLAYING;
    }
    fd->drain_in_progress = false;
    fd->drain_error = false;
    fd->bytes_since_last_output = 0;
    fd->last_input_tick = xTaskGetTickCount();
    fd->last_output_tick = fd->last_input_tick;
    fd->no_output_reported = false;
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        feeder_notify_event(fd, AUDIO_FEEDER_EVENT_DRAIN_FAILED, ret);
    }
    return ret;
}

esp_err_t audio_processor_mixer_open(audio_play_handle_t pb, audio_feeder_handle_t fd)
{
    if (!pb || !fd) {
        ESP_LOGE(TAG, "Invalid playback or feeder handle for mixer open");
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t ret = av_processor_audio_info_validate(audio_get_play_io_info(), "play");
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ret;}, "Invalid mixer output audio info");
    if (audio_manager.enable_mixer) {
        ESP_LOGW(TAG, "Audio mixer already enabled");
        return ESP_OK;
    }
    const av_processor_audio_info_t *play_io_info = audio_get_play_io_info();
    ESP_LOGI(TAG, "Initializing audio render...");
    esp_audio_render_cfg_t cfg = {
        .max_stream_num = AUDIO_RENDER_STREAM_TYPE_MAX,
        .out_sample_info = {
            .sample_rate = play_io_info->sample_rate,
            .bits_per_sample = play_io_info->sample_bits,
            .channel = play_io_info->channels,
        },
        .out_writer = audio_render_write_hdlr,
    };
    ret = esp_audio_render_create(&cfg, &audio_manager.render_handle);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ret;}, "Failed to create audio render");

    esp_audio_render_stream_get(audio_manager.render_handle, ESP_AUDIO_RENDER_FIRST_STREAM, &audio_manager.stream[AUDIO_RENDER_STREAM_FEEDER]);
    esp_audio_render_stream_get(audio_manager.render_handle, ESP_AUDIO_RENDER_SECOND_STREAM, &audio_manager.stream[AUDIO_RENDER_STREAM_PLAYBACK]);
    audio_manager.mixer_feeder = fd;
    audio_manager.mixer_playback = pb;

    esp_audio_render_mixer_gain_t feeder_mixer_gain = {0};
    feeder_mixer_gain.initial_gain = fd->config.feeder_mixer_gain.initial_gain;
    feeder_mixer_gain.target_gain = fd->config.feeder_mixer_gain.target_gain;
    feeder_mixer_gain.transition_time = fd->config.feeder_mixer_gain.transition_time;
    esp_audio_render_stream_set_mixer_gain(audio_manager.stream[AUDIO_RENDER_STREAM_FEEDER], &feeder_mixer_gain);

    esp_audio_render_mixer_gain_t playback_mixer_gain = {0};
    playback_mixer_gain.initial_gain = pb->config.mixer_gain.initial_gain;
    playback_mixer_gain.target_gain = pb->config.mixer_gain.target_gain;
    playback_mixer_gain.transition_time = pb->config.mixer_gain.transition_time;
    esp_audio_render_stream_set_mixer_gain(audio_manager.stream[AUDIO_RENDER_STREAM_PLAYBACK], &playback_mixer_gain);

    esp_audio_render_sample_info_t render_sample_info = {
        .sample_rate = play_io_info->sample_rate,
        .bits_per_sample = play_io_info->sample_bits,
        .channel = play_io_info->channels,
    };
    esp_audio_render_set_out_sample_info(audio_manager.render_handle, &render_sample_info);
    esp_err_t err = esp_audio_render_stream_open(audio_manager.stream[AUDIO_RENDER_STREAM_PLAYBACK], &render_sample_info);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to open audio render stream");
        goto cleanup_and_exit;
    }
    err = esp_audio_render_stream_open(audio_manager.stream[AUDIO_RENDER_STREAM_FEEDER], &render_sample_info);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to open audio render stream");
        goto cleanup_and_exit;
    }

    audio_manager.enable_mixer = true;

    return ESP_OK;

cleanup_and_exit:
    for (int i = 0; i < AUDIO_RENDER_STREAM_TYPE_MAX; i++) {
        if (audio_manager.stream[i]) {
            esp_audio_render_stream_close(audio_manager.stream[i]);
            audio_manager.stream[i] = NULL;
        }
    }
    SAFE_CLEANUP(audio_manager.render_handle, esp_audio_render_destroy);
    audio_manager.mixer_playback = NULL;
    audio_manager.mixer_feeder = NULL;
    audio_manager.enable_mixer = false;
    return err;
}

esp_err_t audio_processor_mixer_close(void)
{
    if (!audio_manager.enable_mixer) {
        ESP_LOGE(TAG, "Audio mixer not enabled");
        return ESP_FAIL;
    }
    for (int i = 0; i < AUDIO_RENDER_STREAM_TYPE_MAX; i++) {
        if (audio_manager.stream[i]) {
            esp_audio_render_stream_close(audio_manager.stream[i]);
            audio_manager.stream[i] = NULL;
        }
    }
    SAFE_CLEANUP(audio_manager.render_handle, esp_audio_render_destroy);
    audio_manager.mixer_playback = NULL;
    audio_manager.mixer_feeder = NULL;
    audio_manager.enable_mixer = false;
    return ESP_OK;
}

esp_err_t audio_processor_ramp_control(audio_mixer_focus_mode_t mode)
{
    if (!audio_manager.enable_mixer || !audio_manager.render_handle) {
        ESP_LOGE(TAG, "Audio render not initialized or mixer not enabled, enable_mixer: %d, render_handle: %p", audio_manager.enable_mixer, audio_manager.render_handle);
        return ESP_ERR_INVALID_STATE;
    }
    if (!audio_manager.stream[AUDIO_RENDER_STREAM_FEEDER] || !audio_manager.stream[AUDIO_RENDER_STREAM_PLAYBACK]) {
        ESP_LOGE(TAG, "Audio render streams not available");
        return ESP_ERR_INVALID_STATE;
    }
    switch (mode) {
        case AUDIO_MIXER_FOCUS_FEEDER:
            esp_audio_render_stream_set_fade(audio_manager.stream[AUDIO_RENDER_STREAM_FEEDER], true);
            esp_audio_render_stream_set_fade(audio_manager.stream[AUDIO_RENDER_STREAM_PLAYBACK], false);
            break;
        case AUDIO_MIXER_FOCUS_PLAYBACK:
            esp_audio_render_stream_set_fade(audio_manager.stream[AUDIO_RENDER_STREAM_PLAYBACK], true);
            esp_audio_render_stream_set_fade(audio_manager.stream[AUDIO_RENDER_STREAM_FEEDER], false);
            break;
        case AUDIO_MIXER_FOCUS_BALANCED:
            esp_audio_render_stream_set_fade(audio_manager.stream[AUDIO_RENDER_STREAM_FEEDER], true);
            esp_audio_render_stream_set_fade(audio_manager.stream[AUDIO_RENDER_STREAM_PLAYBACK], true);
            break;
        default:
            ESP_LOGE(TAG, "Invalid focus mode: %d", mode);
            return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}
