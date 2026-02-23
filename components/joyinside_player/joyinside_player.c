#include "stdio.h"
#include "stdlib.h"
#include "joyinside_player.h"
#include <string.h>
#include <sys/stat.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "wav_decoder.h"
#include "freertos/queue.h"
#include "freertos/idf_additions.h"
#include "esp_heap_caps.h"

//#include "freertos/ringbuf.h"

//#include <esp_err.h>
#include "esp_board_init.h"
#include <dirent.h>

#include "joyinside_err.h"
#include "joyinside_log.h"

#include "joyinside_time.h"

#include "opus.h"

#include "ringbuf.h"

//#include "ring_buf.h"

#define CODEC_CHANNEL 2
#define CODEC_SAMPLE_RATE 16000
#define PLAY_FRAME_BIT 16
#define PLAY_FRAME_SIZE_MS 60
#define PLAY_FRAME_SIZE (CODEC_SAMPLE_RATE * PLAY_FRAME_SIZE_MS / 1000 * (PLAY_FRAME_BIT/8))

#define PLAY_FRAME_2S_SIZE (PLAY_FRAME_SIZE * (2*1000) / PLAY_FRAME_SIZE_MS)
#define PLAY_FRAME_500MS_SIZE (PLAY_FRAME_SIZE * (200) / PLAY_FRAME_SIZE_MS)

//#define PLAY_FRAME_SIZE 1024
//#define RINGBUF_MAX_SIZE (CODEC_SAMPLE_RATE * 4)  //4s data, 
#define RINGBUF_MAX_SIZE (PLAY_FRAME_SIZE * 2)


typedef enum {
    JOYINSIDE_PLAYER_IDLE = 0,
    JOYINSIDE_PLAYER_PLAY = 1,
    JOYINSIDE_PLAYER_PAUSE,
    JOYINSIDE_PLAYER_CONTINUE,
    JOYINSIDE_PLAYER_STOP,
}player_state_t;

typedef struct
{
    QueueHandle_t player_queue;
    int rb_size;
    int frame_size;

    player_state_t player_state;
    int running;

    //TaskHandle_t stream_in;
    //TaskHandle_t stream_out;
    
    //ringbuf_handle_t pcm_data;
    //ringbuf_handle_t opus_data;

    QueueHandle_t pcm_queue;
    QueueHandle_t opus_queue;

    EventGroupHandle_t player_event;

} joyinside_player_handle_t;

#define PCM_OUT_EVENT_ID (0x01 << 0)
#define WAV_OUT_EVENT_ID (0x01 << 1)
#define OPUS_OUT_EVENT_ID (0x01 << 2)

static joyinside_player_handle_t *_global_player = NULL;

static void joyinside_stream_out_task(void *arg)
{
    joyinside_player_handle_t *player = arg;
    int16_t* buffer = malloc(PLAY_FRAME_SIZE * sizeof(unsigned char));
    if (!buffer) {
        joyinside_log_err("OOM at alloc strem out task.");
        vTaskDelete(NULL);
        return;
    }
    int ret = 0, play = 0;
    while(player->running) {
        if ((uxQueueMessagesWaiting(player->pcm_queue) >= 5)) {
            while (uxQueueMessagesWaiting(player->pcm_queue) > 0) {
                memset(buffer, 0x00, PLAY_FRAME_SIZE);
                xQueueReceive(player->pcm_queue, buffer, 0);
                esp_audio_play(buffer, PLAY_FRAME_SIZE, 0);
            }
        } else {
            memset(buffer, 0x00, PLAY_FRAME_SIZE);
            esp_audio_play(buffer, PLAY_FRAME_SIZE, 0);
        }     
        esp_audio_set_speed(1.0);
        #if 0
        if (play || rb_bytes_filled(player->pcm_data) > PLAY_FRAME_500MS_SIZE) {
            ret = rb_read(player->pcm_data, (char *)buffer, PLAY_FRAME_SIZE, 30/portTICK_PERIOD_MS);
            if (ret > 0 ) {
                play = 1;
            } else {
                play = 0;
            }
        }
        
        #if 0
        if (rb_bytes_filled(player->pcm_data) > (PLAY_FRAME_SIZE*6)) {
            esp_audio_set_speed(1.0);
        } else if (rb_bytes_filled(player->pcm_data) > (PLAY_FRAME_SIZE*3)){
            esp_audio_set_speed(1.25);
        } else {
            esp_audio_set_speed(1.5);
        }
        #endif
        #endif
        //esp_audio_play(buffer, PLAY_FRAME_SIZE, 0);
        #if 0
        vTaskDelay(30 / portTICK_PERIOD_MS);
        #endif
    }
    vTaskDelete(NULL);
    return;
}

struct opus_data {
    int len;
    int index;
    uint8_t *data;
};

static void joyinside_stream_opus_decoder_task(void *arg)
{
    joyinside_player_handle_t *player = arg;
    int16_t* buffer = malloc(PLAY_FRAME_SIZE * sizeof(unsigned char)*2);
    if (!buffer) {
        joyinside_log_err("OOM at alloc stream out buffer.");
        vTaskDelete(NULL);
        return;
    }
    int errcode = 1;
    #define DECODEC_RATE 16000
    #define DECODE_CHANNEL 1

#if 0
    #define CACHE_MAX_SIZE (16*1000*4)

    int cache_len = 0;
    uint8_t *cache = (uint8_t *)heap_caps_malloc(CACHE_MAX_SIZE, MALLOC_CAP_SPIRAM);
    if ( !cache ) {
        joyinside_log_err("OOM at alloc cache.");
        vTaskDelete(NULL);
        return;
    }
#endif 
    unsigned char *opus_buff = (unsigned char *)buffer + PLAY_FRAME_SIZE;

    struct opus_data *opus_data = NULL;

    OpusDecoder *decoder = opus_decoder_create(DECODEC_RATE, DECODE_CHANNEL, &errcode);
    if (!decoder || errcode != OPUS_OK) {
        joyinside_log_err("opus create decoder error.\n");
        free(buffer);
        return;
    }
    opus_decoder_ctl(decoder, OPUS_SET_LSB_DEPTH(16));
    //opus_decoder_ctl(decoder, OPUS_SET_EXPERT_FRAME_DURATION(OPUS_FRAMESIZE_40_MS));

    int ret = 0;
    struct opus_header header = {0x00};
    int index = 0, read_head = 0;
    uint8_t *opus = NULL;
    while(player->running) {
        if (xQueueReceive(player->opus_queue, &opus_data, portMAX_DELAY) == pdPASS) {
            memset(buffer, 0x00, PLAY_FRAME_SIZE);
            ret = opus_decode(decoder, opus_data->data, opus_data->len, buffer, PLAY_FRAME_SIZE, 0);
            if (ret > 0) {
                //rb_write(player->pcm_data, (char *)buffer, PLAY_FRAME_SIZE, 200/portTICK_PERIOD_MS);
                xQueueSend(player->pcm_queue, buffer, portMAX_DELAY);
            }
            free(opus_data);
        }

        #if 0
        memset(buffer, 0x00, PLAY_FRAME_SIZE);
        if (read_head ) {
            if (rb_bytes_filled(player->opus_data) >= header.len) {
                ret = rb_read(player->opus_data, (char *)opus_buff, header.len, portMAX_DELAY);
                if (ret <= 0) {
                    joyinside_log_err("rb read opus data. need %d, but read %d", header.len, ret);
                    rb_reset(player->opus_data);
                    //continue;
                } else {
                    ret = opus_decode(decoder, opus_buff, ret, buffer, PLAY_FRAME_SIZE, 0);
                    //joyinside_log_debug(">>>>>>opus decode: %d", ret);
                    if (ret > 0) {
                        rb_write(player->pcm_data, (char *)buffer, PLAY_FRAME_SIZE, 200/portTICK_PERIOD_MS);
                    }
                    read_head = 0;
                } 
            } else {
                //joyinside_log_warn(">>>>>>not the data len: %d, %d", rb_bytes_filled(player->opus_data), header.len);
                vTaskDelay(PLAY_FRAME_SIZE_MS / portTICK_PERIOD_MS);
            }
        } else {
            if (rb_bytes_filled(player->opus_data) >= sizeof(struct opus_header)) {
                memset(&header, 0x00, sizeof(header));
                ret = rb_read(player->opus_data, (char *)&header, sizeof(struct opus_header), portMAX_DELAY);
                if (ret >= 0 && (strncmp(header.name, OPUS_NAME, sizeof(header.name)) == 0)) {
                    read_head = 1;
                    continue;
                }
            } else {
                /*
                joyinside_log_warn(">>>>>>not the opus_header len: %d, %d", 
                        rb_bytes_filled(player->opus_data), sizeof(struct opus_header));
                */
                vTaskDelay(PLAY_FRAME_SIZE_MS / portTICK_PERIOD_MS);
            }
        }
    #if USE_NO_HEADER
        ret = rb_read(player->play_rb_data, (char *)opus_buff + opus_len, 
                PLAY_FRAME_SIZE - opus_len, PLAY_FRAME_SIZE_MS/portTICK_PERIOD_MS);
        if (ret <= 0) { //未读到数据
            //joyinside_log_debug(">>>>read ret error %d, play empty data.", ret);
            esp_audio_play(buffer, PLAY_FRAME_SIZE, 0); //播放空数据
        } else {
            #if 0
            joyinside_log_debug(">>>>>>>>>>> read ret = %d", ret);
            opus_decode(decoder, opus_buff, ret, buffer, PLAY_FRAME_SIZE, 0);
            esp_audio_play(buffer, PLAY_FRAME_SIZE, 0);
            #else
            const unsigned char *frames[48];
            short sizes[48];
            int payload_offset = 0;
            plen = 0;
            
            
            opus_len += ret; 
            joyinside_log_debug("read opus len: %d - %d", ret, opus_len );

            num_frames = opus_packet_parse(opus_buff, opus_len, 
                               NULL, frames, sizes, &payload_offset);
            if ( num_frames > 0) {
                plen += payload_offset;
                joyinside_log_debug(">>>>>>opus num frames: %d, offset = %d, read buf %p", num_frames, payload_offset, opus_buff);
                for ( i = 0; i < num_frames; i ++) {
                    //memset(buffer, 0x00, PLAY_FRAME_SIZE);
                    joyinside_log_debug("%d frame: %p, size: %d", i, frames[i], sizes[i]);
                    len = opus_decode(decoder, frames[i], sizes[i], buffer, PLAY_FRAME_SIZE, 1);
                    if (len > 0) {
                        joyinside_log_debug(">>>audio pay len: %d", len);
                        esp_audio_play(buffer, len, 0);
                        plen += sizes[i];
                    } else {
                        joyinside_log_err("opus decode error: %d", len);
                    }
                }
                if (opus_len - plen > 0) {
                    memmove(opus_buff, opus_buff + plen, opus_len - plen);
                    opus_len -= (plen);
                } else {
                    opus_len = 0;
                }
            }
            #endif
        }
    #endif
    #endif
    }
   

    if (decoder) {
        opus_decoder_destroy(decoder);
    }
    if (buffer) {
        free(buffer);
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
    #if 0
    _global_player->opus_data = rb_create(PLAY_FRAME_SIZE, 5);
    if (!_global_player->opus_data) {
        joyinside_log_err("OOM at create player ringbuf.");
        return JOYINSIDE_ERR_NO_MEM;
    }
    _global_player->pcm_data = rb_create(PLAY_FRAME_2S_SIZE, 1); //2s data
    if (!_global_player->pcm_data) {
        joyinside_log_err("OOM at create player ringbuf.");
        return JOYINSIDE_ERR_NO_MEM;
    }
    #else
    _global_player->opus_queue = xQueueCreateWithCaps(30, sizeof(struct opus_data *), MALLOC_CAP_SPIRAM);
    if (!_global_player->opus_queue ) {
        joyinside_log_debug("Create opus queue error.");
        return JOYINSIDE_ERR_NO_MEM;
    }
    _global_player->pcm_queue = xQueueCreateWithCaps(5, PLAY_FRAME_SIZE, MALLOC_CAP_SPIRAM);
    if (!_global_player->pcm_queue) {
        joyinside_log_debug("Create opus queue error.");
        return JOYINSIDE_ERR_NO_MEM;
    }

    #endif
    int ret = 0;
    _global_player->player_state = 0;
    _global_player->running = 1;
    #if 1
    ret = xTaskCreatePinnedToCore(joyinside_stream_out_task, "stream_out", 2 * 1024, (void*)_global_player, 12, NULL, 1);
    if (ret != pdPASS) {
        joyinside_log_err("xTaskCreatePinnedToCore Player task error.");
        free(_global_player);
        return JOYINSIDE_ERR_FAIL;
    }
    #endif

    //Must be 8K task
    ret = xTaskCreatePinnedToCore(joyinside_stream_opus_decoder_task, "opus_d", 8 * 1024, (void*)_global_player, 9, NULL, 1);
    if (ret != pdPASS) {
        joyinside_log_err("xTaskCreatePinnedToCore Player task error.");
        free(_global_player);
        return JOYINSIDE_ERR_FAIL;
    }

    return JOYINSIDE_OK;
}

static void joyinside_stream_play_wav_file_task(void *arg)
{
    char *file_name = (char *)arg;

    int channels = CODEC_CHANNEL;
    int sample_rate = CODEC_SAMPLE_RATE;
    void *wav_decoder = wav_decoder_open(file_name);
    if (wav_decoder == NULL) {
        joyinside_log_err("wav file(%s) open failed.\n", file_name);
        vTaskDelete(NULL);
        return;
    } 

    channels = wav_decoder_get_channel(wav_decoder);
    sample_rate = wav_decoder_get_sample_rate(wav_decoder);
    joyinside_log_debug("start to play %s, channels:%d, sample rate:%d \n", file_name, channels, sample_rate );

    unsigned char* buffer = malloc(PLAY_FRAME_SIZE * sizeof(unsigned char));
    if (!buffer) {
        joyinside_log_err("OOM at alloc file play buffer.\n");
        vTaskDelete(NULL);
        return;
    }
    _global_player->player_state = JOYINSIDE_PLAYER_PLAY;
    while (wav_decoder != NULL) {
        switch (_global_player->player_state) {
        case JOYINSIDE_PLAYER_PLAY:
        case JOYINSIDE_PLAYER_CONTINUE:
        {
            int size = wav_decoder_run(wav_decoder, buffer, PLAY_FRAME_SIZE);
            if (size < PLAY_FRAME_SIZE) {
                memset(buffer + size, 0, PLAY_FRAME_SIZE - size);
                wav_decoder_close(wav_decoder);
                wav_decoder = NULL;
            }
            //rb_write(_global_player->pcm_data, (char *)buffer, PLAY_FRAME_SIZE, 200/portTICK_PERIOD_MS);
            xQueueSend(_global_player->pcm_queue, buffer, 200/portTICK_PERIOD_MS);
        }
        break;
        case JOYINSIDE_PLAYER_STOP:
            //rb_reset(_global_player->pcm_data);
            if (wav_decoder) {
                wav_decoder_close(wav_decoder);
                wav_decoder = NULL;
            }
            break;
        case JOYINSIDE_PLAYER_PAUSE:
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
    joyinside_log_info("Wav player task end.\n");
    _global_player->player_state = JOYINSIDE_PLAYER_IDLE;

    vTaskDelete(NULL);
    return;
}

joyinside_err_t joyinside_player_play_wav_file(char *file_name)
{
    if (_global_player->player_state != JOYINSIDE_PLAYER_IDLE) {
        joyinside_log_debug(">>>>>>>>>the player status isn't JOYINSIDE_PLAYER_IDLE.");
        return JOYINSIDE_ERR_BUSY;
    }
    //_global_player->player_state = JOYINSIDE_PLAYER_PLAY;
    //int ret = xTaskCreate(joyinside_stream_play_wav_file_task, "wav_p", 8 * 1024, (void*)file_name, 11, NULL);
    int ret = xTaskCreatePinnedToCore(joyinside_stream_play_wav_file_task, "wav_p", 8 * 1024, (void*)file_name, 11, NULL, 1);
    if ( ret != pdPASS) {
        joyinside_log_err("xTaskCreatePinnedToCore Create play wav file task error.");
    }
    return ESP_OK;
}

#if 0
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

    unsigned char* buffer = malloc(PLAY_FRAME_SIZE * sizeof(unsigned char));
    if (!buffer) {
        joyinside_log_err("OOM at alloc file play buffer.\n");
        return ;
    }

    int play_len = 0;

    while (play_len < pd->len ) {
        switch (_global_player->player_state) {
        case JOYINSIDE_PLAYER_PLAY:
        case JOYINSIDE_PLAYER_CONTINUE:
        {
            int size = ((pd->len - play_len) >= PLAY_FRAME_SIZE)?PLAY_FRAME_SIZE:(pd->len - play_len);
            memcpy(buffer, pd->data + play_len, size);
            if (size < PLAY_FRAME_SIZE) {
                memset(buffer + size, 0, PLAY_FRAME_SIZE - size);
            }
            rb_write(_global_player->pcm_data, (char *)buffer, PLAY_FRAME_SIZE, PLAY_FRAME_SIZE/portTICK_PERIOD_MS);
        }
            break;
        case JOYINSIDE_PLAYER_STOP:
            play_len = pd->len;
            break;
        case JOYINSIDE_PLAYER_PAUSE:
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
    _global_player->player_state = JOYINSIDE_PLAYER_STOP;
    vTaskDelete(NULL);
}
#endif
static uint16_t __index = 0;
int joyinside_player_play_opus(unsigned char *buf, int len)
{
    //joyinside_log_debug(">>>>>>>start player pcm.");
    if (!buf || len <= 0) {
        return JOYINSIDE_ERR_INVALID_ARG;
    }
#if 0
    if (rb_bytes_available(_global_player->opus_data) >= len) {
        rb_write(_global_player->opus_data, (char *)buf, len, 40/portTICK_PERIOD_MS);
    }
#endif

    struct opus_data *opus = malloc(sizeof(struct opus_data) + len);
    if (!opus) {
        joyinside_log_err("OOM at alloc mem.");
        return JOYINSIDE_ERR_NO_MEM;
    }
    opus->data = ((uint8_t *)opus) + sizeof(struct opus_data);
    opus->len = len;
    memcpy(opus->data, buf, len);
    xQueueSend(_global_player->opus_queue, &opus, 200/portTICK_PERIOD_MS);
    return JOYINSIDE_OK;
    
}


void joyinside_player_finish()
{
    if (!_global_player) {
        return;
    }
    _global_player->player_state =  JOYINSIDE_PLAYER_STOP;
    _global_player->running = 0;
    
    return;
}


int joyinside_player_state() 
{
    return _global_player->player_state;
}

int joyinside_player_stop() 
{
    //rb_reset(_global_player->pcm_data);
    return JOYINSIDE_OK;
}

int joyinside_player_pause()
{
    if (_global_player->player_state == JOYINSIDE_PLAYER_PLAY ) {
        _global_player->player_state = JOYINSIDE_PLAYER_PAUSE;
        return JOYINSIDE_OK;
    }
    return JOYINSIDE_ERR_FAIL;
    
}

int joyinside_player_conitnue()
{
    if (_global_player->player_state ==  JOYINSIDE_PLAYER_PAUSE) {
        _global_player->player_state = JOYINSIDE_PLAYER_PLAY;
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
