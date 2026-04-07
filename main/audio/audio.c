
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "audio_processor.h"

#include "joyinside_log.h"
#include "joyinside_err.h"

#include "audio.h"

#include "board.h"
#include "opus_encodec_decodec.h"

typedef struct audio{
    bool running;
    QueueHandle_t audio_queue;
    uint8_t *buffer;
    TaskHandle_t opus_task_handle;
    EventGroupHandle_t pcm_out_event;
}audio_t;

audio_t *_g_audio = NULL;

#define PCM_OUT_EVENT_BIT (1<<0)

#define PLAY_FRAME_SIZE 1920
#define AUDIO_FRAME_MS 60
#define USE_CACHE
#define CACHE_SIZE 5

static void audio_feeder_task(void *arg)
{
    uint8_t* buffer = malloc(PLAY_FRAME_SIZE * sizeof(unsigned char));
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
        memset(buffer, 0x00, PLAY_FRAME_SIZE);
#ifdef USE_CACHE
        if (uxQueueMessagesWaiting(_g_audio->audio_queue) >= CACHE_SIZE || play > 0 ) {
            audio_processor_ramp_control(AUDIO_MIXER_FOCUS_FEEDER);
            memset(buffer, 0x00, PLAY_FRAME_SIZE);
            while(xQueueReceive(_g_audio->audio_queue, buffer, pdMS_TO_TICKS(AUDIO_FRAME_MS)) == pdPASS) {

                if (!_g_audio->running) {
                    break;
                }
                
                if (!xEventGroupGetBits(_g_audio->pcm_out_event) & PCM_OUT_EVENT_BIT) {
                    break;
                }

                audio_feeder_feed_data(buffer, PLAY_FRAME_SIZE);
                memset(buffer, 0x00, PLAY_FRAME_SIZE);
                play = CACHE_SIZE;
            }
            play --;
        } else {
            memset(buffer, 0x00, PLAY_FRAME_SIZE);
            audio_feeder_feed_data(buffer, PLAY_FRAME_SIZE);
            audio_processor_ramp_control(AUDIO_MIXER_FOCUS_PLAYBACK);
            xEventGroupClearBits(_g_audio->pcm_out_event, PCM_OUT_EVENT_BIT);
            //joyinside_log_debug(">>>>>>pcm play wait the bits");
        }
#else
            if (xQueueReceive(_g_audio->audio_queue, buffer, pdMS_TO_TICKS(AUDIO_FRAME_MS)) == pdPASS) {
                audio_processor_ramp_control(AUDIO_MIXER_FOCUS_FEEDER);
                //len = *(int *)buffer;
                //joyinside_log_debug(">>>> start player opus data(%d)", len);
                audio_feeder_feed_data(buffer, PLAY_FRAME_SIZE);
                //board_output_data((int16_t *)buffer, PLAY_FRAME_SIZE);
            } else {
                audio_processor_ramp_control(AUDIO_MIXER_FOCUS_PLAYBACK);
            }
#endif
    }

    free(buffer);
    vTaskDelete(NULL);
}

static void mp3_play_event_cb(audio_player_state_t state, void *ctx) {

    joyinside_log_debug("Mp3 play state: %d", state);
    switch (state) {
    case AUDIO_PLAYER_STATE_IDLE:      /*!< Player is idle */
        break;
    case AUDIO_PLAYER_STATE_PLAYING:   /*!< Player is playing */
        break;
    case AUDIO_PLAYER_STATE_FINISHED:  /*!< Player has finished playing */
    case AUDIO_PLAYER_STATE_STOPPED:   /*!< Player has stopped */
        //app_audio_play_mp3("http://music.163.com/song/media/outer/url?id=1870573357.mp3");
        break;
    case AUDIO_PLAYER_STATE_PAUSED:    /*!< Player is paused */
    case AUDIO_PLAYER_STATE_ERROR:     /*!< Player has encountered an error */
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

    audio_feeder_stop();
    audio_playback_stop();

    audio_processor_mixer_close();

    audio_prompt_close();  
    audio_playback_close();

    audio_feeder_close();

    free(_g_audio); _g_audio = NULL;
}

int audio_init()
{
    if (_g_audio) {
        return JOYINSIDE_ERR_OK;
    }

    _g_audio = (audio_t *)malloc(sizeof(audio_t) + PLAY_FRAME_SIZE);
    if (!_g_audio) {
        joyinside_log_err("OOM at alloc audio.");
        return JOYINSIDE_ERR_NO_MEM;
    }
    _g_audio->running = true;
    _g_audio->buffer = (uint8_t *)_g_audio + sizeof(audio_t);

    _g_audio->audio_queue = xQueueCreateWithCaps(50, PLAY_FRAME_SIZE, MALLOC_CAP_SPIRAM);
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
    mgr_cfg.play_dev = board_get_output_dev();
    mgr_cfg.rec_dev = NULL;
    mgr_cfg.board_sample_rate = 16000;          // 常用采样率，可根据音频文件调整
    mgr_cfg.board_bits = 16;                    // 16位深度
    mgr_cfg.board_channels = 1;                // 立体声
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
    audio_feeder_cfg.feeder_task_config.task_prio = 5;
    audio_feeder_cfg.feeder_task_config.task_core = 1;
    audio_feeder_cfg.feeder_task_config.task_stack_in_ext = true;
    audio_feeder_cfg.decoder_cfg.format = AV_PROCESSOR_FORMAT_ID_PCM;
    audio_feeder_cfg.decoder_cfg.params.pcm.audio_info.sample_bits = 16;
    audio_feeder_cfg.decoder_cfg.params.pcm.audio_info.sample_rate = 16000;
    audio_feeder_cfg.decoder_cfg.params.pcm.audio_info.channels = 1;

    if (audio_feeder_open(&audio_feeder_cfg) != ESP_OK) {
        joyinside_log_err("Failed to open opus feeder player");
        audio_finish();
        return JOYINSIDE_ERR_FAIL;
    }
    
    audio_prompt_config_t prompt_cfg = DEFAULT_AUDIO_PROMPT_CONFIG();
    prompt_cfg.prompt_task_config.task_prio = 10;
    prompt_cfg.prompt_task_config.task_core = 1;
    prompt_cfg.prompt_task_config.task_stack_in_ext = false;
    if (audio_prompt_open(&prompt_cfg) != ESP_OK) {
        joyinside_log_err("audio_prompt_open failed: %d", ret);
        audio_finish();
        return JOYINSIDE_ERR_FAIL;
    }

    audio_playback_config_t mp3_cfg = DEFAULT_AUDIO_PLAYBACK_CONFIG();
    mp3_cfg.playback_task_config.task_core = 1;
    mp3_cfg.event_cb = mp3_play_event_cb;
    if (audio_playback_open(&mp3_cfg) != ESP_OK) {
        joyinside_log_err("Failed to open mp3 background player");
        audio_finish();
        return JOYINSIDE_ERR_FAIL;
    }

    if (audio_processor_mixer_open() != ESP_OK) {
        joyinside_log_err("Failed to open mixer player");
        audio_finish();
        return JOYINSIDE_ERR_FAIL;
    }
   
    if ( audio_feeder_run() != ESP_OK) {
        joyinside_log_err("Failed to run audio feeder.");
        audio_finish();
        return JOYINSIDE_ERR_FAIL;
    }

    ret = xTaskCreatePinnedToCoreWithCaps(audio_feeder_task, "pcm_o", 
            4 * 1024, NULL, 9, &_g_audio->opus_task_handle, 1, MALLOC_CAP_SPIRAM);
    if ( ret != pdPASS || _g_audio->opus_task_handle == NULL) {
        joyinside_log_err("Create stream out task error.");
        audio_finish();
        return JOYINSIDE_ERR_FAIL;
    }

    joyinside_log_info("audio init success.");
    return JOYINSIDE_OK;
}

bool app_audio_play_prompt_wav(const char *uri) 
{
    if (!_g_audio) {
        joyinside_log_warn("Audio not initialized");
        return false;
    }
    opus_decodec_reset();
    app_audio_pcm_out_reset();

    if (audio_prompt_play(uri) != ESP_OK) {
        joyinside_log_err("Failed to play prompt: %s (error)", uri);
        return false;
    }
    joyinside_log_info("Prompt started: %s", uri);
    return true;
}

bool app_audio_play(uint8_t *bin, int len)
{
    if (!bin || len > PLAY_FRAME_SIZE) {
        joyinside_log_err("The opus frame is null or the len(%d) too large.", len);
        return false;
    }

    if (xQueueSend(_g_audio->audio_queue, bin, pdMS_TO_TICKS(200)) != pdPASS) {
        joyinside_log_err("opus queue buffer if full.");
        return false;
    }
    //if (uxQueueMessagesWaiting(_g_audio->audio_queue) >= CACHE_SIZE) {
        xEventGroupSetBits(_g_audio->pcm_out_event, PCM_OUT_EVENT_BIT);
    //}
    return true;
}

bool app_audo_play_mp3_stop()
{
    audio_playback_stop();
    return true;
}

bool app_audio_play_mp3(const char *uri)
{
    joyinside_log_info("Start play mp3: %s", uri);
    if (audio_playback_play(uri) != ESP_OK) {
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
    uint8_t* buffer = malloc(PLAY_FRAME_SIZE * sizeof(unsigned char));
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