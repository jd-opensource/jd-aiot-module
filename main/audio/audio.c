/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "audio_processor.h"

#include "joyinside_log.h"
#include "joyinside_err.h"
#include "joyinside_time.h"

#include "ringbuf.h"

#include "audio.h"

#include "board.h"
#include "opus_encodec_decodec.h"

#include "elastic_pcm_buffer.h"
#include "esp_ae_eq.h"

#include "esp_gmf_afe.h"
#include "esp_gmf_oal_mem.h"

#include "joyinside_event.h"

#include "joyinside.h"

#include "joyinside_mutex.h"

#include "udp_sender.h"

#include "wifi_manager.h"
#include "prox_wakeup_udp.h"
#include "prox_wakeup_mic.h"
#include "joyinside_global.h"

#include "mp3_stream.h"
#if CONFIG_TD_ENABLE_DEBUG_LOG
#include "lat_probe.h"
#include "esp_timer.h"
#endif

#undef USE_AUDIO_AUTO_SPEED
//#define USE_AUDIO_AUTO_SPEED 1

enum audio_state{
    AUDIO_PLAY_STATUS_TTS,
    AUDIO_PLAY_STATUS_HTTP,
};

typedef struct audio{
    bool running;

    //audio_feeder_handle_t feeder;

    audio_feeder_handle_t mp3;
    audio_play_handle_t prompt;

    joyinside_mutex_t *audio_play_mutex;

    ringbuf_handle_t rb;
    EventGroupHandle_t event;

    audio_recorder_handle_t recorder;

    uint32_t seq;

    int state;

    int http_play_len;

    bool prompt_playing;

#ifdef USE_AUDIO_AUTO_SPEED
    elastic_pcm_buffer_t *ebuffer;
#endif

    mp3_stream_t *mp3_stream;

}audio_t;

audio_t *_g_audio = NULL;

#define AUDIO_PLAY_EVENT_BIT (1<<0)

#define PCM_OUT_EVENT_BIT (1<<0)

#define PLAY_FRAME_RATE             16000
#define PLAY_FRAME_BITS             16
#define PLAY_FRAME_MS               60
#define PLAY_FRAME_CHANNEL          4
//#define PLAY_FRAME_SAMPLE           (((PLAY_FRAME_RATE) * (PLAY_FRAME_MS)) / 1000)
#define PLAY_FRAME_BYTES            (((PLAY_FRAME_RATE) * (PLAY_FRAME_CHANNEL)) * (PLAY_FRAME_BITS) / 8 / 1000 * PLAY_FRAME_MS)

#define USE_CACHE
#define CACHE_SIZE 5

static void prompt_play_event_cb(audio_play_state_t state, void *ctx)
{
    joyinside_log_debug("prompt play state: %d", state);
    switch (state) {
    case AUDIO_PLAY_STATE_IDLE:      /*!< Player is idle */
        break;
    case AUDIO_PLAY_STATE_PLAYING:   /*!< Player is playing */
        _g_audio->prompt_playing = true;
        app_audio_play_reset();
        joyinside_mutex_lock(_g_audio->audio_play_mutex);
        break;
    case AUDIO_PLAY_STATE_FINISHED:  /*!< Player has finished playing */
    case AUDIO_PLAY_STATE_STOPPED:   /*!< Player has stopped */
    case AUDIO_PLAY_STATE_ERROR:     /*!< Player has encountered an error */
        //audio_processor_ramp_control(AUDIO_MIXER_FOCUS_FEEDER);
        joyinside_mutex_unlock(_g_audio->audio_play_mutex);
        board_enable_output(false);
        _g_audio->prompt_playing = false;
        break;
    case AUDIO_PLAY_STATE_PAUSED:    /*!< Player is paused */
    default:
            break;
    }
}

void audio_finish()
{
    if (!_g_audio) {
        return;
    }
    _g_audio->running = false;

    audio_feeder_stop(_g_audio->mp3);
    audio_playback_stop(_g_audio->prompt);

    audio_processor_mixer_close();
    
    audio_playback_close(_g_audio->prompt);
    audio_feeder_close(_g_audio->mp3);
    audio_recorder_close(_g_audio->recorder);

    joyinside_mutex_destory(_g_audio->audio_play_mutex);
    if (_g_audio->rb)
        rb_destroy(_g_audio->rb);

    if (_g_audio->mp3_stream) {
        mp3_stream_deinit(_g_audio->mp3_stream);
    }

    free(_g_audio); 
    _g_audio = NULL;
}

static uint64_t reco_frame_count = 0;
static esp_err_t audio_reco_read_cb(uint8_t *data, int data_size, void *ctx)
{
    esp_err_t ret = ESP_OK;

    #if 0
    if (++reco_frame_count % 100 == 0) {
        joyinside_log_debug(">>>>recorder pcm frame len: %llu", reco_frame_count);
    }
    #endif

    ret = board_input_data((int16_t *)data, data_size);
    if (ret == ESP_OK && voice_wakeup_nearby_get() && wifi_manager_is_connected()) {
        int chunk_size = data_size / (PLAY_FRAME_CHANNEL * sizeof(int16_t));
        prox_wakeup_mic_update_rms((int16_t *)data, (chunk_size * PLAY_FRAME_CHANNEL), PLAY_FRAME_CHANNEL);
    } else if (ret != ESP_OK) {
        memset(data, 0x00, data_size);
        //joyinside_log_debug(">>>>>>>>>>>>>> board input size is 0xff, %d", data_size);
        vTaskDelay(pdMS_TO_TICKS(300));
    }
    
    return ESP_OK;
}

static esp_err_t audio_reco_write_cb(uint8_t *data, int data_size, void *ctx)
{
    joyinside_log_debug(">>reco write......");
    return ESP_OK;
}

static esp_err_t audio_player_write_cb(uint8_t *data, int data_size, void *ctx)
{
    #if 0
    static uint64_t _g_time = 0;
    uint64_t t = joyinside_get_tick_ms();
    //if (_g_time != 0 && t - _g_time > 20) {
        //joyinside_log_debug(">>>board_output_data: %llu", );
        elastic_pcm_buffer_status_t status = elastic_pcm_buffer_get_status(_g_audio->ebuffer);
        joyinside_log_debug("opus decodec: %d, audio output %llu ms: elastic level=%u/%u state=%s prefill=%s speed=%.2fx underflow=%" PRIu32 " overflow=%" PRIu32,
                opus_get_decode_count(),
                t - _g_time, 
                (unsigned)status.level,
                (unsigned)status.capacity,
                elastic_pcm_buffer_state_to_string(status.state),
                status.prefill_mode ? "yes" : "no",
                status.recommended_speed,
                status.underflow_count,
                status.overflow_count);
    //}
    _g_time = t;
    #endif
    //joyinside_log_debug(">>>>>>>>>audio output data len: %d", data_size);
    //return ESP_OK;
    board_output_data((int16_t *)data, data_size);
    return ESP_OK;
}

static esp_err_t pcm_output_cb(void *ctx, const void *data, size_t size,
                                const elastic_pcm_buffer_frame_meta_t *meta)
{
    joyinside_log_debug(">>>>feed the frame data: %ld.", size);
    //board_output_data((int16_t *)data, size);
    //audio_feeder_feed_data(_g_audio->feeder, data, size);
    if (speaker_enable_get() && audio_enable_get()) {
        board_output_data((int16_t *)data, size); 
    }
    #if 0
    if (!_g_audio->buffer) {
        audio_feeder_feed_data(_g_audio->feeder, data, size);
    } else {
        int offset = 0, copy_len = 0;
        while(size > 0) {
            if (_g_audio->buffer_len >= PLAY_FRAME_BYTES ) {
                joyinside_log_debug(">>>>feed the frame data.");
                audio_feeder_feed_data(_g_audio->feeder, _g_audio->buffer, _g_audio->buffer_len);
                _g_audio->buffer_len = 0;
            } else {
                copy_len = PLAY_FRAME_BYTES - _g_audio->buffer_len;
                if (copy_len > size) 
                    copy_len = size;
                memcpy(_g_audio->buffer + _g_audio->buffer_len, data + offset, copy_len);
                size -= copy_len;
                _g_audio->buffer_len += copy_len;
            }
        }
    }
    #endif
    return ESP_OK;
}

#define JOYINSIDE_WAKEUP_EVENT 0x10000

static void wakeup_det_result_cb(bool need_wakeup)
{
    joyinside_log_info("wakeup result:%d\n", need_wakeup);
    if (need_wakeup) {
        chat_status_set(true);
        chat_capture_set(true);            
        joyinside_set_event(JOYINSIDE_WAKEUP_EVENT); 
    }
}

static void audio_recorder_event_cb(audio_recorder_handle_t recorder, void *event, void *ctx)
{
    (void)recorder;
    (void)ctx;
    esp_gmf_afe_evt_t *afe_event = (esp_gmf_afe_evt_t *)event;

    if (!afe_event) {
        joyinside_log_warn("Recorder event: NULL event");
        return;
    }

    switch (afe_event->type) {
        case ESP_GMF_AFE_EVT_WAKEUP_START: {
            joyinside_log_info("AFE event: WAKEUP_START");
#if CONFIG_TD_ENABLE_DEBUG_LOG
            /* 轮次起点（冷启动：唤醒词触发） */
            lat_turn_begin();
            /* W 的起点：必须紧随 lat_turn_begin()，且早于下方任何
             * chat_capture_set(true)，否则开麦边沿取不到唤醒锚点 */
            lat_mark_wakeup();
#endif
            if (voice_wakeup_get()) {
                if (voice_wakeup_nearby_get()) {
                    if (wifi_manager_is_connected()) {
                        prox_wakeup_udp_set_local_rms(PROX_DEV_TYPE_S3_MODULE, true, prox_wakeup_mic_get_fixed_rms());
                        prox_wakeup_udp_start_det_window(wakeup_det_result_cb);
                    } else {
                        chat_status_set(true);
                        chat_capture_set(true);            
                        joyinside_set_event(JOYINSIDE_WAKEUP_EVENT); 
                    }
                } else {
                    chat_status_set(true);
                    chat_capture_set(true);            
                    joyinside_set_event(JOYINSIDE_WAKEUP_EVENT); 
                }
            }
        }break;
        case ESP_GMF_AFE_EVT_WAKEUP_END:
            joyinside_log_info("AFE event: WAKEUP_END");
            break;
        case ESP_GMF_AFE_EVT_VAD_START:
            joyinside_log_info("AFE event: VAD_START");
#if CONFIG_TD_ENABLE_DEBUG_LOG
            /* 轮次起点（连续对话：无二次唤醒词）。
             * 门控：仅在处于采集态且未在播放提示音时开轮，避免被
             * TTS/提示音经 AEC 残留触发的 VAD 开出假轮次。 */
            if (chat_capture_get() && !app_audio_promppt_playing_get()) {
                lat_turn_begin();
            }
#endif
            break;
        case ESP_GMF_AFE_EVT_VAD_END:
            joyinside_log_info("AFE event: VAD_END");
#if CONFIG_TD_ENABLE_DEBUG_LOG
            /* X 的起点：本地判定用户闭嘴 */
            if (chat_capture_get()) {
                lat_mark_vad_end();
            }
#endif
            break;
        case ESP_GMF_AFE_EVT_VCMD_DECT_TIMEOUT:
            joyinside_log_info("AFE event: VCMD_TIMEOUT");
            break;
        default:
            joyinside_log_info("AFE event type: %d", afe_event->type);
            break;
    }
}

extern bool get_chat_status();
extern int joyinside_ws_write_bin(unsigned char *bin, int len);

static void recorder_drain_task(void *arg)
{
    (void)arg;
#define DRAIN_BUF_SIZE 128
    uint8_t *audio_data = malloc(DRAIN_BUF_SIZE);
    if (!audio_data) {
        joyinside_log_err("Failed to allocate audio buffer");
        vTaskDeleteWithCaps(NULL);
        return;
    }

    joyinside_log_info("Recorder drain task started");
    uint32_t read_count = 0;
    uint32_t send_count = 0;
    while (_g_audio->running) {
        int len = audio_recorder_read_data(_g_audio->recorder, audio_data, DRAIN_BUF_SIZE);   //60ms/1frame
        if (len > 0) {
            if (joyinside_cloud_is_connected() && chat_capture_get() && !app_audio_promppt_playing_get()) {
#if CONFIG_TD_ENABLE_DEBUG_LOG
                int64_t t0 = esp_timer_get_time();
#endif
                if (joyinside_ws_write_bin(audio_data, len) == JOYINSIDE_OK) {
#if CONFIG_TD_ENABLE_DEBUG_LOG                    
                    /* 写入耗时异常 → TCP 发送缓冲已积压（bufferbloat），
                     * 该轮测出的 X 偏大，不可归入云端账 */
                    int64_t cost = esp_timer_get_time() - t0;
                    if (cost > 60000) {
                        /* 带轮次号, 便于脚本侧把阻塞归到具体某一轮 */
                        uint32_t _lat_turn = lat_get_turn_id();
                        if (_lat_turn != 0) {
                            joyinside_log_warn("[LAT] t%u SEND_SLOW cost=%dms",
                                               (unsigned)_lat_turn, (int)(cost / 1000));
                        } else {
                            joyinside_log_warn("[LAT] SEND_SLOW cost=%dms", (int)(cost / 1000));
                        }
                    }
#endif
                    udp_sender_send(audio_data, len);
                    if ((++send_count % 100) == 0) {
                        joyinside_log_debug("recorder send cloud=%" PRIu32 " last_bytes=%d", read_count, len);
                    }
                } else {
                    joyinside_log_err(">>>>>>>> joyinside_ws_write_bin error.");
                }
            }
            #if 0
            if ((++read_count % 300) == 0) {
                joyinside_log_debug("recorder read_count=%" PRIu32 " last_bytes=%d", read_count, len);
            }
            #endif
        } else if (len <= 0) {
            vTaskDelay(pdMS_TO_TICKS(30));
        }
    }
    joyinside_log_info("Recorder drain task end.");
    vTaskDeleteWithCaps(NULL);
    return;
}

#if 0
#define TTS_LIMITE_MS 300
static void mp3_play_task(void *arg)
{
    (void)arg;
#define BUF_SIZE 512
    char *buf = malloc(BUF_SIZE);
    if (!buf) {
        joyinside_log_err("Failed to allocate audio buffer");
        vTaskDelete(NULL);
        return;
    }
    int ret = 0, plen = 0;
    uint64_t play_count = 0;
    while (_g_audio->running) {
        xEventGroupWaitBits(_g_audio->event, 
                AUDIO_PLAY_EVENT_BIT, pdFALSE, pdFALSE, portMAX_DELAY);
        if (!_g_audio->running) {
            break;
        }
        plen = rb_read(_g_audio->rb, buf, BUF_SIZE, portMAX_DELAY);
        if (plen > 0) {
            joyinside_mutex_lock(_g_audio->audio_play_mutex);
            ret = audio_feeder_feed_data(_g_audio->mp3, (uint8_t *)buf, plen);
            joyinside_mutex_unlock(_g_audio->audio_play_mutex);
            if (ret != ESP_OK) {
                joyinside_log_err("TTS feeder error: %d", ret);
            }
            if (++play_count % 1000 == 0) {
                joyinside_log_debug(">>>>play tts frame %d", play_count);
            }
            if (_g_audio->state == AUDIO_PLAY_STATUS_HTTP) {
                _g_audio->http_play_len += plen;
            }
        }
    }
    vTaskDelete(NULL);
    return;
}
#endif

int audio_init(int run_level)
{
    esp_err_t ret = ESP_OK;

    if (_g_audio) {
        return JOYINSIDE_ERR_OK;
    }

    _g_audio = (audio_t *)heap_caps_malloc(sizeof(audio_t) + PLAY_FRAME_BYTES, MALLOC_CAP_SPIRAM);
    if (!_g_audio) {
        joyinside_log_err("OOM at alloc audio.");
        return JOYINSIDE_ERR_NO_MEM;
    }
    memset(_g_audio, 0x00, sizeof(audio_t));
    _g_audio->running = true;
    _g_audio->prompt_playing = false;

    //capture_status_set(true);

    _g_audio->audio_play_mutex = joyinside_mutex_create();
    if (!_g_audio->audio_play_mutex) {
        joyinside_log_err("joyinside audio mutex create error.");
        audio_finish();
        return JOYINSIDE_ERR_FAIL;
    }

    audio_manager_config_t mgr_cfg = DEFAULT_AUDIO_MANAGER_CONFIG();
    mgr_cfg.rec_io.read_cb = audio_reco_read_cb;
    mgr_cfg.rec_io.write_cb = NULL;
    strcpy(mgr_cfg.mic_layout, "MRMM");   

    mgr_cfg.play_io.read_cb = NULL;
    mgr_cfg.play_io.write_cb = audio_player_write_cb;
    mgr_cfg.play_io.audio_info.channels = 1;
    mgr_cfg.play_io.audio_info.sample_bits = 16;
    mgr_cfg.play_io.audio_info.sample_rate = 16000;
    //mgr_cfg.play_io.audio_info.frame_duration = 60;

    ret = audio_manager_init(&mgr_cfg);
    if (ret != ESP_OK) {
        joyinside_log_err("audio_manager_init failed: %d", ret);
        audio_finish();
        return JOYINSIDE_ERR_FAIL;
    }
    
    audio_play_config_t prompt_cfg = DEFAULT_AUDIO_PLAY_CONFIG();
    prompt_cfg.task_config.task_prio = 8;
    prompt_cfg.task_config.task_core = 1;
    prompt_cfg.task_config.task_stack_in_ext = true;
    prompt_cfg.block_until_done = true;
    prompt_cfg.event_cb = prompt_play_event_cb;
    prompt_cfg.priority = 100;
    if (audio_playback_open(&prompt_cfg, &(_g_audio->prompt)) != ESP_OK) {
        joyinside_log_err("audio_prompt_open failed: %d", ret);
        audio_finish();
        return JOYINSIDE_ERR_FAIL;
    }

    if (run_level == 0) {
#if 0
        _g_audio->mp3_stream = mp3_stream_init();
        if (!_g_audio->mp3_stream) {
            joyinside_log_err("mp3_stream init error.");
            audio_finish();
            return JOYINSIDE_ERR_FAIL;   
        }
#endif

        audio_recorder_config_t rcfg = DEFAULT_AUDIO_RECORDER_CONFIG();
        
        rcfg.recorder_task_config.task_core = 1;
        rcfg.recorder_task_config.task_stack_in_ext = true;
        
        rcfg.afe_feed_task_config.task_stack_in_ext = true;
        rcfg.afe_feed_task_config.task_stack = 128*1024;
        
        rcfg.afe_fetch_task_config.task_stack = 32*1024;
        rcfg.afe_fetch_task_config.task_stack_in_ext = true;

        rcfg.afe_config.frontend_type = AV_PROCESSOR_FRONTEND_TYPE_AFE;
        rcfg.afe_config.mode.afe.afe_mode = AFE_MODE_HIGH_PERF;
        rcfg.afe_config.mode.afe.afe_type = AFE_TYPE_FD;
        rcfg.afe_config.mode.afe.algo_mask = 
                                        AV_PROCESSOR_AFE_FLAG_AEC_ENABLE |
                                        AV_PROCESSOR_AFE_FLAG_AI_MODE_WAKEUP |
                                        AV_PROCESSOR_AFE_FLAG_NS_ENABLE |
#if CONFIG_TD_ENABLE_DEBUG_LOG
                                        /* VAD 仅为延迟探针服务。注意：开启后 esp-sr 会在
                                         * AFE 内额外实例化 WebRTC VAD，AFE_MODE_HIGH_PERF
                                         * 下其工作内存落在内部 DRAM，与 BLE controller
                                         * 争抢同一块池 —— 内部余量紧张时须关闭本宏。 */
                                        AV_PROCESSOR_AFE_FLAG_VAD_ENABLE |
#endif
                                        AV_PROCESSOR_AFE_FLAG_AGC_ENABLE;
#if CONFIG_TD_ENABLE_DEBUG_LOG
        /* VAD 参数：仅用于产生 VAD_START/VAD_END 事件做延迟探针。
         * AFE 的 VAD 只在唤醒窗口内启用（见 esp_gmf_afe.c 状态机），
         * 且不参与音频数据的取舍 —— 上行仍由 chat_capture_get() 全权控制，
         * 不会丢帧、不会截断送往云端的音频流。
         * vad_min_noise_ms 从组件默认的 1000ms 调到 300ms：
         * 这是「判定闭嘴」前必须观察到的静音时长，直接等于 VAD_END 的滞后量，
         * 越小则 X 的起点越贴近真实闭嘴点。*/
        rcfg.afe_config.mode.afe.vad_mode = 4;           /* 1-4，越大对人声越灵敏 */
        rcfg.afe_config.mode.afe.vad_min_speech_ms = 64;
        rcfg.afe_config.mode.afe.vad_min_noise_ms = 300;
        /* VAD_END 后进入 WAIT_FOR_SLEEP，该时间内无人声则回 IDLE 并关掉 VAD。
         * 默认 2000ms 偏短：用户中途停顿超过 2s 再接着说，后半句就不再有 VAD 事件，
         * X 的起点会停在停顿处导致偏大。放宽到 8s。
         * WAKEUP_END 在本工程仅打日志，放宽无业务副作用。*/
        rcfg.afe_config.mode.afe.wakeup_end_time_ms = 8000;
        rcfg.afe_config.mode.afe.wakeup_time_ms = 10000;
#endif /* CONFIG_TD_ENABLE_DEBUG_LOG */
        rcfg.recorder_event_cb = audio_recorder_event_cb;
        rcfg.encoder_cfg.format = AV_PROCESSOR_FORMAT_ID_OPUS;
        rcfg.encoder_cfg.params.opus.bitrate = 16000;
        rcfg.encoder_cfg.params.opus.enable_vbr = false;
        rcfg.encoder_cfg.params.opus.audio_info.channels = 1;
        rcfg.encoder_cfg.params.opus.audio_info.frame_duration = 60;
        rcfg.encoder_cfg.params.opus.audio_info.sample_bits = 16;
        rcfg.encoder_cfg.params.opus.audio_info.sample_rate = 16000;

        ret = audio_recorder_open(&rcfg, &(_g_audio->recorder));
        if ( ret != ESP_OK) {
            joyinside_log_err("audio_recorder_open failed: %d", ret);
            audio_finish();
            return JOYINSIDE_ERR_FAIL;
        }
        av_processor_decoder_config_t mp3_d_cfg = {0};

        mp3_d_cfg.format = AV_PROCESSOR_FORMAT_ID_MP3;
        audio_feeder_config_t mp3_cfg = DEFAULT_AUDIO_FEEDER_CONFIG();
        memcpy((void *)&mp3_cfg.decoder_cfg, &mp3_d_cfg, sizeof(av_processor_decoder_config_t));
        mp3_cfg.feeder_task_config.task_core = 1;
        mp3_cfg.feeder_task_config.task_stack = 32*1024;
        mp3_cfg.feeder_task_config.task_prio = 7;
        mp3_cfg.feeder_task_config.task_stack_in_ext = true;
        if (audio_feeder_open(&mp3_cfg, &(_g_audio->mp3)) != ESP_OK) {
            joyinside_log_err("Failed to open opus feeder player");
            audio_finish();
            return JOYINSIDE_ERR_FAIL;
        }

        if ( audio_feeder_start(_g_audio->mp3) != ESP_OK) {
            joyinside_log_err("Failed to run audio feeder.");
            audio_finish();
            return JOYINSIDE_ERR_FAIL;
        }

#if 0
        if (audio_processor_mixer_open(_g_audio->mp3, _g_audio->feeder) != ESP_OK) {
            joyinside_log_err("Failed to open mixer player");
            audio_finish();
            return JOYINSIDE_ERR_FAIL;
        }
#endif
    
#if 0
        ret = xTaskCreatePinnedToCoreWithCaps(audio_feeder_task, "pcm_o", 
                4 * 1024, NULL, 9, &_g_audio->opus_task_handle, 1, MALLOC_CAP_SPIRAM);
        if ( ret != pdPASS || _g_audio->opus_task_handle == NULL) {
            joyinside_log_err("Create stream out task error.");
            audio_finish();
            return JOYINSIDE_ERR_FAIL;
    }
#endif

#ifdef USE_AUDIO_AUTO_SPEED
        elastic_pcm_buffer_cfg_t e_cfg = ELASTIC_PCM_BUFFER_CFG_DEFAULT(1920);
        elastic_pcm_buffer_pipeline_cfg_t pipeline_cfg = {
            .sample_rate = PLAY_FRAME_RATE,
            .channel = PLAY_FRAME_CHANNEL,
            .bits_per_sample = PLAY_FRAME_BITS,
            .consumer_task_stack_size = 4096,
            .consumer_task_priority = 8,
            .consumer_idle_ms = 20,
            .output_cb = pcm_output_cb,
            .output_ctx = NULL,
        };

        #if 0
        cfg.min_speed = 0.82f;
        cfg.normal_speed = 1.00f;
        cfg.max_speed = 1.18f;
        #endif

        #if 1
        e_cfg.capacity = 64;
        e_cfg.start_watermark = 20;    //300ms
        e_cfg.low_watermark = 10;      //100ms
        e_cfg.high_watermark = 25;    //500ms
        e_cfg.target_watermark = 15;   //200ms
        e_cfg.min_speed = 0.95f;
        e_cfg.normal_speed = 1.00f;
        e_cfg.max_speed = 1.1f;
        #endif

        _g_audio->ebuffer = elastic_pcm_buffer_create(&e_cfg);
        ESP_ERROR_CHECK(_g_audio->ebuffer != NULL ? ESP_OK : ESP_ERR_NO_MEM);

        if (!_g_audio->ebuffer) {
            joyinside_log_err("OOM at elastic_pcm_buffer_create");
        }

        ESP_ERROR_CHECK(elastic_pcm_buffer_set_pipeline(_g_audio->ebuffer, &pipeline_cfg));
        if (!_g_audio->ebuffer) {
            joyinside_log_err("OOM at elastic_pcm_buffer_create");
        }
        esp_err_t er = elastic_pcm_buffer_start(_g_audio->ebuffer);
        if (er != ESP_OK) {
            joyinside_log_err("elastic_pcm_buffer_start error: %d", er);
        }
        ESP_ERROR_CHECK(er);
        ESP_ERROR_CHECK(elastic_pcm_buffer_session_begin(_g_audio->ebuffer));

#endif

        if (xTaskCreatePinnedToCoreWithCaps(recorder_drain_task, "rec_drain", 
                                            4 * 1024, NULL, 10, NULL, 1, MALLOC_CAP_SPIRAM) != pdPASS) {
                joyinside_log_err("Failed to create drain task");
        }

    }

    

#ifdef CONFIG_VENDOR_DEMO 
    esp_ae_eq_handle_t eq_handle = NULL;
    esp_ae_eq_filter_para_t eq_filters[] = {
        //{.filter_type = ESP_AE_EQ_FILTER_HIGH_PASS, .fc = 350, .q = 6.0f, .gain = 0.0f},
        //{.filter_type = ESP_AE_EQ_FILTER_PEAK, .fc = 400, .q = 1.0f, .gain = 6.0f},
        //{.filter_type = ESP_AE_EQ_FILTER_PEAK, .fc = 1200, .q = 3.0f, .gain = -3.0f}
    };

    esp_ae_eq_cfg_t eq_cfg = {
        .sample_rate = PLAY_FRAME_RATE,
        .channel = PLAY_FRAME_CHANNEL,
        .bits_per_sample = PLAY_FRAME_BITS,
        .filter_num = sizeof(eq_filters) / sizeof(eq_filters[0]),
        .para = eq_filters};

    esp_ae_err_t a_ret = esp_ae_eq_open(&eq_cfg, &eq_handle);
    if (a_ret != ESP_AE_ERR_OK) {
        joyinside_log_err("Failed to create EQ handle");
    }
#endif

    #if 0
    if (xTaskCreatePinnedToCoreWithCaps(mp3_play_task, "mp3_play", 
            4 * 1024, NULL, 5, NULL, 1, MALLOC_CAP_SPIRAM) != pdPASS) {
                joyinside_log_err("Failed to create drain task");
    }
    #endif

    joyinside_log_info("audio init success.");
    return JOYINSIDE_OK;
}

bool app_audio_asr_prompt()
{
    return app_audio_play_prompt_wav("file://v/d/s.wav");
}

bool app_audio_exit_prompt(int num)
{
    if (!_g_audio || !_g_audio->prompt) {
        joyinside_log_warn("Audio not initialized in app_audio_exit_prompt");
        return false;
    }

    char __file[64] = {0x00};
    if (num > 0) {
        snprintf(__file, sizeof(__file), "file://v/d/voice_exit_%d.wav", num-1);
    } else {
        snprintf(__file, sizeof(__file),"%s", "file://v/d/voice_exit.wav");
    } 
    joyinside_log_debug("voice exit notify file: %s", __file);
    return app_audio_play_prompt_wav(__file);
    return true;
}

bool app_audio_play_prompt_wav(const char *uri) 
{
    if (!_g_audio || !_g_audio->prompt) {
        joyinside_log_warn("Audio not initialized");
        return false;
    }
    app_audio_play_reset();
    if (audio_enable_get() && speaker_enable_get()) {
        board_enable_output(true);
    }
    if (audio_playback_play(_g_audio->prompt, uri) != ESP_OK) {
        joyinside_log_err("Failed to play prompt: %s (error)", uri);
        return false;
    }
    return true;
}

#if 0
bool app_audio_play(uint8_t *bin, int len)
{
    joyinside_mutex_lock(_g_audio->audio_play_mutex);
#define CHUNK 512
    for (int i = 0; i < len; i += CHUNK) {
        int chunk = (len - i) < CHUNK ? (len - i) : CHUNK;   // ✅ 关键：取剩余与CHUNK的较小值
        int fed = audio_feeder_feed_data(_g_audio->mp3, bin + i, chunk);
        if (fed != ESP_OK) {                     // ✅ 检查喂数据结果（按你的API返回值调整）
            joyinside_log_err("feed_data failed(%d) at offset %d", fed, i);
            joyinside_mutex_unlock(_g_audio->audio_play_mutex);
            return false;
        }
    }
    joyinside_mutex_unlock(_g_audio->audio_play_mutex);
    //audio_feeder_feed_data(_g_audio->feeder, bin, len);
    return true;
}
#endif

void app_audio_record_reset()
{
    if (_g_audio && _g_audio->recorder) {
        //audio_recorder_resume(_g_audio->recorder);
    }        
}
extern int joyinside_cloud_tts_rb_reset();

void app_audio_play_reset()
{
    if (!_g_audio) {
        return;
    }
#ifdef USE_AUDIO_AUTO_SPEED
    if (_g_audio && _g_audio->ebuffer) {
        elastic_pcm_buffer_flush(_g_audio->ebuffer);
        elastic_pcm_buffer_session_end(_g_audio->ebuffer, ELASTIC_PCM_BUFFER_STOP_MODE_DISCARD);
    }
#endif
    joyinside_cloud_tts_rb_reset();
    mp3_stream_reset(_g_audio->mp3_stream);

#ifdef USE_AUDIO_AUTO_SPEED
    if (_g_audio && _g_audio->ebuffer) {
        elastic_pcm_buffer_session_begin(_g_audio->ebuffer);
        char buf[640] = {0x00};
        for (int i = 0; i < 1; i++) {
            //elastic_pcm_buffer_push(_g_audio->ebuffer, buf, sizeof(buf), _g_audio->seq++);
        }
    }
#endif
}

bool app_audio_promppt_playing_get()
{
    return _g_audio?_g_audio->prompt_playing:false;
}

static void on_audio_frame(const uint8_t *frame, int frame_len,
                           const mp3_frame_info_t *info, void *user)
{
    #if 0
    joyinside_log_debug("mp3 frame infomation:\n");
    joyinside_log_debug("\tbitrate: %d kbps", info->bitrate);
    joyinside_log_debug("\tsamplerate: %d Hz", info->samplerate);
    joyinside_log_debug("\tframe length: %d", info->frame_length);
    joyinside_log_debug("\tversion: %s", info->version_index==0?"MPEG1":"MPEG2/2.5");
    joyinside_log_debug("\tlayer: Layer%s", (info->layer_index==0)?"I":(info->layer_index==1?"II":"III"));
    joyinside_log_debug("\tchannel: %s", 
        info->channel_mode==0?"Strereo":(info->channel_mode==1?"JointStereo":(info->channel_mode==2?"DualChannel":"Mono")));
    joyinside_log_debug("\tmpeg1: %s", info->is_mpeg1?"true":"false");
    #endif

    //app_audio_play(frame, frame_len);

    joyinside_mutex_lock(_g_audio->audio_play_mutex);
    int fed = audio_feeder_feed_data(_g_audio->mp3, frame, frame_len);
    if (fed != ESP_OK) {                     // ✅ 检查喂数据结果（按你的API返回值调整）
        joyinside_log_err("feed_data failed(%d) at offset %d", fed, frame_len);
        joyinside_mutex_unlock(_g_audio->audio_play_mutex);
        return;
    }
    joyinside_mutex_unlock(_g_audio->audio_play_mutex);

    return;
}

bool app_audio_play(uint8_t *data, int len)
{
#if 0
    mp3_stream_feed(_g_audio->mp3_stream, data, len, on_audio_frame, NULL, NULL);
#else
    if (!_g_audio || !_g_audio->audio_play_mutex || !_g_audio->mp3) {
        return false;
    }

    joyinside_mutex_lock(_g_audio->audio_play_mutex);
    audio_feeder_feed_data(_g_audio->mp3, data, len);
    joyinside_mutex_unlock(_g_audio->audio_play_mutex);
#endif
    return true;
}