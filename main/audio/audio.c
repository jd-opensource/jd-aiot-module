
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "audio_processor.h"

#include "joyinside_log.h"
#include "joyinside_err.h"
#include "joyinside_time.h"

#include "audio.h"

#include "board.h"
#include "opus_encodec_decodec.h"

#include "elastic_pcm_buffer.h"
#include "esp_ae_eq.h"

#define USE_AUDIO_AUTO_SPEED 1

typedef struct audio{
    bool running;
    QueueHandle_t audio_queue;
    uint8_t *buffer;
    int buffer_len;
    TaskHandle_t opus_task_handle;
    EventGroupHandle_t pcm_out_event;

    audio_feeder_handle_t feeder;
    audio_play_handle_t prompt;
    audio_play_handle_t mp3;
    audio_play_state_t mp3_state;

    uint32_t seq;

#ifdef USE_AUDIO_AUTO_SPEED
    elastic_pcm_buffer_t *ebuffer;
#endif

}audio_t;

audio_t *_g_audio = NULL;

#define PCM_OUT_EVENT_BIT (1<<0)

#define PLAY_FRAME_RATE             16000
#define PLAY_FRAME_BITS             16
#define PLAY_FRAME_MS               60
#define PLAY_FRAME_CHANNEL          1
//#define PLAY_FRAME_SAMPLE           (((PLAY_FRAME_RATE) * (PLAY_FRAME_MS)) / 1000)
#define PLAY_FRAME_BYTES            (((PLAY_FRAME_RATE) * (PLAY_FRAME_CHANNEL)) * (PLAY_FRAME_BITS) / 8 / 1000 * PLAY_FRAME_MS)

#define USE_CACHE
#define CACHE_SIZE 5

#if 0
static void audio_feeder_task(void *arg)
{
    uint8_t* buffer = malloc(PLAY_FRAME_BYTES * sizeof(unsigned char));
    if (!buffer) {
        joyinside_log_err("OOM at alloc strem out task.");
        vTaskDelete(NULL);
        return;
    }
    int play = 0;
    while( _g_audio->running ) {

        xEventGroupWaitBits(_g_audio->pcm_out_event, 
                    PCM_OUT_EVENT_BIT, pdFALSE, pdFALSE, portMAX_DELAY);
        
        if (!_g_audio->running) {
            break;
        }
        memset(buffer, 0x00, PLAY_FRAME_BYTES);
    #if 0
        if (uxQueueMessagesWaiting(_g_audio->audio_queue) >= CACHE_SIZE || play > 0 ) {
            audio_processor_ramp_control(AUDIO_MIXER_FOCUS_FEEDER);
            memset(buffer, 0x00, PLAY_FRAME_BYTES);
            while(xQueueReceive(_g_audio->audio_queue, buffer, pdMS_TO_TICKS(PLAY_FRAME_MS)) == pdPASS) {

                if (!_g_audio->running) {
                    break;
                }
                
                if (!xEventGroupGetBits(_g_audio->pcm_out_event) & PCM_OUT_EVENT_BIT) {
                    break;
                }

                //audio_feeder_feed_data(_g_audio->feeder, buffer, PLAY_FRAME_BYTES);
                //board_output_data((int16_t *)buffer, PLAY_FRAME_BYTES);
                elastic_pcm_buffer_push(_g_audio->ebuffer, buffer, PLAY_FRAME_BYTES, _g_audio->seq++);
                memset(buffer, 0x00, PLAY_FRAME_BYTES);
                play = CACHE_SIZE;
            }
            play --;
        } else {
            memset(buffer, 0x00, PLAY_FRAME_BYTES);
            //audio_feeder_feed_data(_g_audio->feeder, buffer, PLAY_FRAME_BYTES);
            audio_processor_ramp_control(AUDIO_MIXER_FOCUS_PLAYBACK);
            xEventGroupClearBits(_g_audio->pcm_out_event, PCM_OUT_EVENT_BIT);
            //joyinside_log_debug(">>>>>>pcm play wait the bits");
        }
#else
            if (xQueueReceive(_g_audio->audio_queue, buffer, pdMS_TO_TICKS(PLAY_FRAME_MS)) == pdPASS) {
                audio_processor_ramp_control(AUDIO_MIXER_FOCUS_FEEDER);
                //len = *(int *)buffer;
                //joyinside_log_debug(">>>> start player opus data(%d)", len);
                //audio_feeder_feed_data(buffer, PLAY_FRAME_BYTES);
                //board_output_data((int16_t *)buffer, PLAY_FRAME_SIZE);
                //elastic_pcm_buffer_push(_g_audio->ebuffer, buffer, PLAY_FRAME_BYTES, _g_audio->seq++);
            } else {
                audio_processor_ramp_control(AUDIO_MIXER_FOCUS_PLAYBACK);
            }
#endif
    }

    free(buffer);
    vTaskDelete(NULL);
}

#endif

static void mp3_play_event_cb(audio_play_state_t state, void *ctx) {

    //joyinside_log_debug("Mp3 play state: %d", state);
    switch (state) {
    case AUDIO_PLAY_STATE_IDLE:      /*!< Player is idle */
        break;
    case AUDIO_PLAY_STATE_PLAYING:   /*!< Player is playing */
        break;
    case AUDIO_PLAY_STATE_FINISHED:  /*!< Player has finished playing */
    case AUDIO_PLAY_STATE_STOPPED:   /*!< Player has stopped */
        //app_audio_play_mp3("http://music.163.com/song/media/outer/url?id=1870573357.mp3");
    case AUDIO_PLAY_STATE_PAUSED:    /*!< Player is paused */
    case AUDIO_PLAY_STATE_ERROR:     /*!< Player has encountered an error */
         audio_processor_ramp_control(AUDIO_MIXER_FOCUS_FEEDER);
    default:
            break;
    }
    _g_audio->mp3_state = state;
}

static void prompt_play_event_cb(audio_play_state_t state, void *ctx)
{
    joyinside_log_debug("prompt play state: %d", state);
    switch (state) {
    case AUDIO_PLAY_STATE_IDLE:      /*!< Player is idle */
        break;
    case AUDIO_PLAY_STATE_PLAYING:   /*!< Player is playing */
        break;
    case AUDIO_PLAY_STATE_FINISHED:  /*!< Player has finished playing */
    case AUDIO_PLAY_STATE_STOPPED:   /*!< Player has stopped */
    case AUDIO_PLAY_STATE_ERROR:     /*!< Player has encountered an error */
        //audio_processor_ramp_control(AUDIO_MIXER_FOCUS_FEEDER);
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

    audio_feeder_stop(_g_audio->feeder);
    audio_playback_stop(_g_audio->mp3);
    audio_playback_stop(_g_audio->prompt);

    audio_processor_mixer_close();

    //audio_prompt_close();  
    audio_playback_close(_g_audio->mp3);
    audio_playback_close(_g_audio->prompt);
    audio_feeder_close(_g_audio->feeder);

    free(_g_audio); _g_audio = NULL;
}

static esp_err_t audio_io_read_cb(uint8_t *data, int data_size, void *ctx)
{
    return board_input_data((int16_t *)data, data_size);
}


static esp_err_t audio_io_write_cb(uint8_t *data, int data_size, void *ctx)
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
    return board_output_data((int16_t *)data, data_size);    
}

static esp_err_t pcm_output_cb(void *ctx, const void *data, size_t size,
                                const elastic_pcm_buffer_frame_meta_t *meta)
{
    //joyinside_log_debug(">>>>feed the frame data: %ld.", size);
    //board_output_data((int16_t *)data, size);
    audio_feeder_feed_data(_g_audio->feeder, data, size);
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

int audio_init()
{
    if (_g_audio) {
        return JOYINSIDE_ERR_OK;
    }

    _g_audio = (audio_t *)malloc(sizeof(audio_t) + PLAY_FRAME_BYTES);
    if (!_g_audio) {
        joyinside_log_err("OOM at alloc audio.");
        return JOYINSIDE_ERR_NO_MEM;
    }
    memset(_g_audio, 0x00, sizeof(audio_t));
    _g_audio->running = true;
    _g_audio->buffer = (uint8_t *)_g_audio + sizeof(audio_t);
    _g_audio->buffer_len = 0;

    _g_audio->audio_queue = xQueueCreateWithCaps(5, PLAY_FRAME_BYTES, MALLOC_CAP_SPIRAM);
    if ( !_g_audio->audio_queue ) {
        joyinside_log_err("xQueueCreateWithCaps failed.");
        audio_finish();
        return JOYINSIDE_ERR_FAIL;
    }

    _g_audio->pcm_out_event = xEventGroupCreate();
    if (!_g_audio->pcm_out_event) {
        joyinside_log_err("pcm_out_event create error.");
        audio_finish();
        return JOYINSIDE_ERR_FAIL;
    }

    audio_manager_config_t mgr_cfg = DEFAULT_AUDIO_MANAGER_CONFIG();
    //mgr_cfg.play_dev = board_get_output_dev();
    //mgr_cfg.rec_dev = NULL;
    //mgr_cfg.play_io.read_cb = audio_io_read_cb;
    mgr_cfg.play_io.write_cb = audio_io_write_cb;
    mgr_cfg.board_sample_rate = PLAY_FRAME_RATE;          // 常用采样率，可根据音频文件调整
    mgr_cfg.board_bits = PLAY_FRAME_BITS;                    // 16位深度
    mgr_cfg.board_channels = PLAY_FRAME_CHANNEL;                // 立体声
    //mgr_cfg.play_volume = 70;                  // 默认音量
    //mgr_cfg.rec_volume = 50;                   // 录音音量（未使用）
    //mgr_cfg.enable_mixer = true;               // 必须启用混音器

    esp_err_t ret = audio_manager_init(&mgr_cfg);
    if (ret != ESP_OK) {
        joyinside_log_err("audio_manager_init failed: %d", ret);
        audio_finish();
        return JOYINSIDE_ERR_FAIL;
    }

    audio_feeder_config_t audio_feeder_cfg = DEFAULT_AUDIO_FEEDER_CONFIG();
    audio_feeder_cfg.feeder_task_config.task_stack = 4096;
    audio_feeder_cfg.feeder_task_config.task_prio = 3;
    audio_feeder_cfg.feeder_task_config.task_core = 1;
    audio_feeder_cfg.feeder_task_config.task_stack_in_ext = true;
    audio_feeder_cfg.decoder_cfg.format = AV_PROCESSOR_FORMAT_ID_PCM;
    audio_feeder_cfg.decoder_cfg.params.pcm.audio_info.sample_bits = PLAY_FRAME_BITS;
    audio_feeder_cfg.decoder_cfg.params.pcm.audio_info.sample_rate = PLAY_FRAME_RATE;
    audio_feeder_cfg.decoder_cfg.params.pcm.audio_info.channels = PLAY_FRAME_CHANNEL;
    audio_feeder_cfg.decoder_cfg.params.pcm.audio_info.frame_duration = PLAY_FRAME_MS;
    
    if (audio_feeder_open(&audio_feeder_cfg, &(_g_audio->feeder)) != ESP_OK) {
        joyinside_log_err("Failed to open opus feeder player");
        audio_finish();
        return JOYINSIDE_ERR_FAIL;
    }
    
    #if 0
    audio_prompt_config_t prompt_cfg = DEFAULT_AUDIO_PROMPT_CONFIG();
    prompt_cfg.prompt_task_config.task_prio = 10;
    prompt_cfg.prompt_task_config.task_core = 1;
    prompt_cfg.prompt_task_config.task_stack_in_ext = false;
    if (audio_prompt_open(&prompt_cfg, &(_g_audio->prompt)) != ESP_OK) {
        joyinside_log_err("audio_prompt_open failed: %d", ret);
        audio_finish();
        return JOYINSIDE_ERR_FAIL;
    }
    #endif
    audio_play_config_t prompt_cfg = DEFAULT_AUDIO_PLAY_PROMPT_CONFIG();
    prompt_cfg.task_config.task_prio = 8;
    prompt_cfg.task_config.task_core = 1;
    prompt_cfg.task_config.task_stack_in_ext = false;
    prompt_cfg.event_cb = prompt_play_event_cb;
    if (audio_playback_open(&prompt_cfg, &(_g_audio->prompt)) != ESP_OK) {
        joyinside_log_err("audio_prompt_open failed: %d", ret);
        audio_finish();
        return JOYINSIDE_ERR_FAIL;
    }

    audio_play_config_t mp3_cfg = DEFAULT_AUDIO_PLAY_CONFIG();
    mp3_cfg.task_config.task_core = 1;
    mp3_cfg.task_config.task_prio = 9;
    mp3_cfg.event_cb = mp3_play_event_cb;
    if (audio_playback_open(&mp3_cfg, &(_g_audio->mp3)) != ESP_OK) {
        joyinside_log_err("Failed to open mp3 background player");
        audio_finish();
        return JOYINSIDE_ERR_FAIL;
    }

    if (audio_processor_mixer_open(_g_audio->mp3, _g_audio->feeder) != ESP_OK) {
        joyinside_log_err("Failed to open mixer player");
        audio_finish();
        return JOYINSIDE_ERR_FAIL;
    }
   
    if ( audio_feeder_start(_g_audio->feeder) != ESP_OK) {
        joyinside_log_err("Failed to run audio feeder.");
        audio_finish();
        return JOYINSIDE_ERR_FAIL;
    }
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
    e_cfg.min_speed = 0.92f;
    e_cfg.normal_speed = 1.00f;
    e_cfg.max_speed = 1.25f;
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

    joyinside_log_info("audio init success.");
    return JOYINSIDE_OK;
}

bool app_audio_asr_prompt()
{
    #if 0
    app_audio_pcm_out_reset();
    elastic_pcm_buffer_session_end(_g_audio->ebuffer, ELASTIC_PCM_BUFFER_STOP_MODE_DISCARD);
    elastic_pcm_buffer_flush(_g_audio->ebuffer);
    elastic_pcm_buffer_session_begin(_g_audio->ebuffer);
    #if 1
    audio_processor_ramp_control(AUDIO_MIXER_FOCUS_PLAYBACK);
    if (audio_playback_play(_g_audio->mp3, "file://v/d/s.wav") != ESP_OK) {
        joyinside_log_err("Failed to play ASR prompt.");
        return false;
    }
    audio_processor_ramp_control(AUDIO_MIXER_FOCUS_FEEDER);
    #endif
    vTaskDelay(pdMS_TO_TICKS(100));
    return true;
    #else
    return app_audio_play_prompt_wav("file://v/d/s.wav");
    #endif
}

bool app_audio_play_prompt_wav(const char *uri) 
{
    if (!_g_audio || !_g_audio->prompt) {
        joyinside_log_warn("Audio not initialized");
        return false;
    }
    app_audio_play_reset();
    //audio_processor_ramp_control(AUDIO_MIXER_FOCUS_PLAYBACK);
    audio_playback_stop(_g_audio->prompt);

    //audio_processor_ramp_control(AUDIO_MIXER_FOCUS_BALANCED);
    if (audio_playback_play(_g_audio->prompt, uri) != ESP_OK) {
        joyinside_log_err("Failed to play prompt: %s (error)", uri);
        return false;
    }
    //audio_processor_ramp_control(AUDIO_MIXER_FOCUS_FEEDER);
    //vTaskDelay(pdMS_TO_TICKS(100));
        
    joyinside_log_info("Prompt started: %s", uri);
    return true;
}

bool app_audio_play(uint8_t *bin, int len)
{
    //joyinside_log_debug("app_audio_play len: %d", len);    
    #ifdef USE_AUDIO_AUTO_SPEED
    elastic_pcm_buffer_push(_g_audio->ebuffer, bin, len, _g_audio->seq++);
    #else
    audio_feeder_feed_data(_g_audio->feeder, bin, len);
    #endif
#if 0
    if (!bin || len > PLAY_FRAME_BYTES) {
        joyinside_log_err("The opus frame is null or the len(%d) too large.", len);
        return false;
    }
    
    #if 1
    if (xQueueSend(_g_audio->audio_queue, bin, pdMS_TO_TICKS(200)) != pdPASS) {
        joyinside_log_err("opus queue buffer if full.");
        return false;
    }
    //if (uxQueueMessagesWaiting(_g_audio->audio_queue) >= CACHE_SIZE) {
        xEventGroupSetBits(_g_audio->pcm_out_event, PCM_OUT_EVENT_BIT);
    //}
    #else
    _g_audio->seq = 0;
    if (elastic_pcm_buffer_push(_g_audio->ebuffer, bin, len, _g_audio->seq++) != ESP_OK) {
        joyinside_log_err("elastic_pcm_buffer_push error.");
        return false;
    }
    #endif
#endif
    return true;
}

bool app_audio_stop_mp3()
{
    if (_g_audio->mp3) {
        joyinside_log_info("mp3 stop");
        audio_playback_stop(_g_audio->mp3);
    }
    return true;
}

audio_play_state_t app_audio_mp3_state()
{
    return _g_audio?_g_audio->mp3_state:AUDIO_PLAY_STATE_ERROR;
}

bool app_audio_play_mp3(const char *uri)
{
    joyinside_log_info("Start play mp3: %s", uri);

    audio_processor_ramp_control(AUDIO_MIXER_FOCUS_BALANCED);

    audio_playback_stop(_g_audio->mp3);
    if (audio_playback_play(_g_audio->mp3, uri) != ESP_OK) {
        joyinside_log_err("audio player audio file %s error", uri);
        return false;
    }
    return true;
}

void app_audio_pcm_out_reset()
{
    if (!_g_audio || !_g_audio->audio_queue || !_g_audio->pcm_out_event) {
        joyinside_log_err("audio not init when the pcm out reset.");
        return;
    }
    uint8_t* buffer = malloc(PLAY_FRAME_BYTES * sizeof(unsigned char));
    if (!buffer) {
        joyinside_log_err("OOM at alloc strem out task.");
        return;
    }
    xEventGroupClearBits(_g_audio->pcm_out_event, PCM_OUT_EVENT_BIT);
    while(xQueueReceive(_g_audio->audio_queue, buffer, 0) == pdPASS) {
        //Donothing, just drop the pcm buffer.
    }
    free(buffer);
    return;
}

void app_audio_record_reset()
{
    opus_encode_pcm_reset();
    opus_encodec_queue_reset();
}

void app_audio_play_reset()
{
#ifdef USE_AUDIO_AUTO_SPEED
    if (_g_audio && _g_audio->ebuffer) {
        elastic_pcm_buffer_flush(_g_audio->ebuffer);
        elastic_pcm_buffer_session_end(_g_audio->ebuffer, ELASTIC_PCM_BUFFER_STOP_MODE_DISCARD);
    }
#endif
    
    opus_decodec_reset();
    app_audio_pcm_out_reset();
#ifdef USE_AUDIO_AUTO_SPEED
    if (_g_audio && _g_audio->ebuffer) {
        elastic_pcm_buffer_session_begin(_g_audio->ebuffer);
        char buf[640] = {0x00};
        for (int i = 0; i < 1; i++) {
            elastic_pcm_buffer_push(_g_audio->ebuffer, buf, sizeof(buf), _g_audio->seq++);
        }
    }
#endif

}
