#include "stdio.h"
#include "stdlib.h"
#include "joyinside_player.h"
#include <string.h>
#include <sys/stat.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "wav_decoder.h"
#include "freertos/queue.h"

//#include <esp_err.h>
#include "esp_board_init.h"
#include <dirent.h>



#include "joyinside_err.h"
#include "joyinside_log.h"

#define CODEC_CHANNEL 2
#define CODEC_SAMPLE_RATE 16000

typedef enum {
    JOYINSDIE_PLAYER_IDLE = 0,
    JOYINSDIE_PLAYER_PLAY = 1,
    JOYINSDIE_PLAYER_PAUSE,
    JOYINSDIE_PLAYER_CONTINUE,
    JOYINSDIE_PLAYER_STOP,
}player_state_t;

typedef struct
{
    QueueHandle_t player_queue;
    int rb_size;
    int frame_size;

    player_state_t player_state;
    int running;

    TaskHandle_t stream_in;
    TaskHandle_t stream_out;
} joyinside_player_handle_t;

static joyinside_player_handle_t *_global_player = NULL;

#define PLAYER_FRAME_SIZE 1024
#define RINGBUF_MAX_SIXE (PLAYER_FRAME_SIZE * 2)

static void joyinside_stream_out_task(void *arg)
{
    joyinside_player_handle_t *player = arg;
    int16_t* buffer = malloc(player->frame_size * sizeof(unsigned char));
    if (!buffer) {
        joyinside_log_err("OOM at alloc stream out buffer.");
        vTaskDelete(NULL);
        return;
    }
    int16_t* zero_buffer = calloc(player->frame_size, sizeof(unsigned char));
    if (!zero_buffer) {
        joyinside_log_err("OOM at alloc zero stream out buffer.");
        vTaskDelete(NULL);
        return;
    }
    printf("create stream_out\n");
    while (player->running) {
        switch (player->player_state) {
        case JOYINSDIE_PLAYER_PLAY: // play
        case JOYINSDIE_PLAYER_CONTINUE: // continue
            //memset(buffer, 0x00, player->frame_size);
            if (xQueueReceive(player->player_queue, buffer, portMAX_DELAY) == pdPASS) {
                esp_audio_play(buffer, player->frame_size, portMAX_DELAY);
            }
            break;

        case JOYINSDIE_PLAYER_PAUSE: // pause or stop
            esp_audio_play(zero_buffer, player->frame_size, portMAX_DELAY);
            break;
        case JOYINSDIE_PLAYER_STOP:
            while(uxQueueMessagesWaiting(player->player_queue) > 0) {
                xQueueReceive(player->player_queue, buffer, portMAX_DELAY);
            }
            player->player_state = JOYINSDIE_PLAYER_IDLE;
            break;
        default: // exit
            // i2s_zero_dma_buffer(0);
            vTaskDelay(16 / portTICK_PERIOD_MS);
        }
    }
    if (buffer) {
        free(buffer);
    }
    if (player) {
        free(player);
    }

    vTaskDelete(NULL);
}

joyinside_err_t joyinside_player_init()
{
    if (_global_player) {
        return JOYINSIDE_OK;
    }
    _global_player = malloc(sizeof(joyinside_player_handle_t));
    if (!_global_player) {
        return JOYINSIDE_ERR_NO_MEM;
    }

    _global_player->frame_size = PLAYER_FRAME_SIZE;
    _global_player->rb_size = RINGBUF_MAX_SIXE;
    _global_player->player_queue = xQueueCreate(RINGBUF_MAX_SIXE / _global_player->frame_size, _global_player->frame_size);
    _global_player->player_state = 0;
    _global_player->running = 1;
    xTaskCreatePinnedToCore(&joyinside_stream_out_task, "stream_out", 2 * 1024, (void*)_global_player, 8, NULL, 1);

    return JOYINSIDE_OK;
}

static void joyinside_stream_play_wav_file_task(void *arg)
{
    char *file_name = (char *)arg;

    int channels = CODEC_CHANNEL;
    int sample_rate = CODEC_SAMPLE_RATE;
    void *wav_decoder = wav_decoder_open(file_name);
    if (wav_decoder == NULL) {
        joyinside_log_err("wav file(%d) open failed.\n", file_name);
        return;
    } 

    channels = wav_decoder_get_channel(wav_decoder);
    sample_rate = wav_decoder_get_sample_rate(wav_decoder);
    joyinside_log_debug("start to play %s, channels:%d, sample rate:%d \n", file_name, channels, sample_rate );

    unsigned char* buffer = malloc(_global_player->frame_size * sizeof(unsigned char));
    if (!buffer) {
        joyinside_log_err("OOM at alloc file play buffer.\n");
        return;
    }
    while (wav_decoder != NULL) {
        switch (_global_player->player_state) {
        case JOYINSDIE_PLAYER_PLAY:
        case JOYINSDIE_PLAYER_CONTINUE:
        {
            int size = wav_decoder_run(wav_decoder, buffer, _global_player->frame_size);
            if (size < _global_player->frame_size) {
                memset(buffer + size, 0, _global_player->frame_size - size);
                wav_decoder_close(wav_decoder);
                wav_decoder = NULL;
            }
            xQueueSend(_global_player->player_queue, buffer, portMAX_DELAY);
        }
        break;
        case JOYINSDIE_PLAYER_STOP:
            if (wav_decoder) {
                wav_decoder_close(wav_decoder);
                wav_decoder = NULL;
            }
            break;
        case JOYINSDIE_PLAYER_PAUSE:
            vTaskDelay(16 / portTICK_PERIOD_MS);
            break;
        default:
            vTaskDelay(16 / portTICK_PERIOD_MS);
            break;
        }
    }
    if (buffer) {
        free(buffer);
    }
    vTaskDelay(16 / portTICK_PERIOD_MS);
    _global_player->player_state = JOYINSDIE_PLAYER_STOP;
    vTaskDelete(NULL);
}

joyinside_err_t joyinside_player_play_wav_file(char *file_name)
{
    if (_global_player->player_state != JOYINSDIE_PLAYER_IDLE) {
        return JOYINSIDE_ERR_BUSY;
    }
    _global_player->player_state = JOYINSDIE_PLAYER_PLAY;
    xTaskCreatePinnedToCore(&joyinside_stream_play_wav_file_task, "file_player_in", 4 * 1024, (void*)file_name, 8, NULL, 1);
    return ESP_OK;
}

struct pcm_data {
    unsigned char *data;
    int len;
};

static void joyinside_stream_play_pcm_task(void *arg)
{
    struct pcm_data *pd = (struct pcm_data *)arg;

    if (!pd || !pd->data  || pd->len <= 0) {
        vTaskDelete(NULL);
        return ;
    }

    unsigned char* buffer = malloc(_global_player->frame_size * sizeof(unsigned char));
    if (!buffer) {
        joyinside_log_err("OOM at alloc file play buffer.\n");
        return ;
    }

    int play_len = 0;

    while (play_len < pd->len ) {
        switch (_global_player->player_state) {
        case JOYINSDIE_PLAYER_PLAY:
        case JOYINSDIE_PLAYER_CONTINUE:
        {
            int size = ((pd->len - play_len) >= _global_player->frame_size)?_global_player->frame_size:(pd->len - play_len);
            memcpy(buffer, pd->data + play_len, size);
            if (size < _global_player->frame_size) {
                memset(buffer + size, 0, _global_player->frame_size - size);
            }
            xQueueSend(_global_player->player_queue, buffer, portMAX_DELAY);
        }
            break;
        case JOYINSDIE_PLAYER_STOP:
            play_len = pd->len;
            break;
        case JOYINSDIE_PLAYER_PAUSE:
            vTaskDelay(16 / portTICK_PERIOD_MS);
            break;
        default:
            vTaskDelay(16 / portTICK_PERIOD_MS);
            break;
        }
    }
    if (buffer) {
        free(buffer);
    }
    if (pd) {
        free(pd);
    }
    vTaskDelay(16 / portTICK_PERIOD_MS);
    _global_player->player_state = JOYINSDIE_PLAYER_STOP;
    vTaskDelete(NULL);
}

int joyinside_player_play_pcm(unsigned char *buf, int len)
{
    if (!buf || len <= 0) {
        return JOYINSIDE_ERR_INVALID_ARG;
    }
    struct pcm_data *pd = (struct pcm_data *)malloc(sizeof(struct pcm_data));
    if (!pd) {
        return JOYINSIDE_ERR_NO_MEM;
    }
    _global_player->player_state = JOYINSDIE_PLAYER_PLAY;
    xTaskCreatePinnedToCore(&joyinside_stream_play_pcm_task, "pcm_player_in", 2 * 1024, (void*)pd, 8, NULL, 1);

    return JOYINSIDE_OK;
}


void joyinside_player_finish()
{
    if (!_global_player) {
        return;
    }
    _global_player->player_state =  JOYINSDIE_PLAYER_STOP;
    _global_player->running = 0;
    
    return;
}


int joyinside_player_state() 
{
    return _global_player->player_state;
}

int joyinside_player_stop() 
{
    if (_global_player->player_state != JOYINSDIE_PLAYER_IDLE) {
        _global_player->player_state = JOYINSDIE_PLAYER_STOP;
        return JOYINSIDE_OK;
    }
    return JOYINSIDE_ERR_FAIL;
}

int joyinside_player_pause()
{
    if (_global_player->player_state == JOYINSDIE_PLAYER_PLAY ) {
        _global_player->player_state = JOYINSDIE_PLAYER_PAUSE;
        return JOYINSIDE_OK;
    }
    return JOYINSIDE_ERR_FAIL;
    
}

int joyinside_player_conitnue()
{
    if (_global_player->player_state == JOYINSDIE_PLAYER_PLAY ) {
        _global_player->player_state = JOYINSDIE_PLAYER_PAUSE;
        return JOYINSIDE_OK;
    }
    return JOYINSIDE_ERR_FAIL;
}


void joyinside_player_increase_vol(void *handle)
{
    int vol = 0;
    esp_audio_get_play_vol(&vol);
    if (vol < 50) {
        vol += 3;
    } else if (vol < 70) {
        vol += 2;
    } else if (vol < 95) {
        vol += 1;
    } else {
        vol = 95;
    }
    esp_audio_set_play_vol(vol);
}

void joyinside_player_decrease_vol(void *handle)
{
    int vol = 65;
    esp_audio_get_play_vol(&vol);
    if (vol >= 95) {
        vol -= 1;
    } else if (vol >= 70) {
        vol -= 2;
    } else if (vol > 50) {
        vol -= 3;
    } else {
        vol = 50;
    }

    esp_audio_set_play_vol(vol);
}


