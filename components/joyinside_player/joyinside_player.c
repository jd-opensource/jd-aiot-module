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
//#include "esp_board_init.h"
#include <dirent.h>

#include "joyinside_err.h"
#include "joyinside_log.h"

#include "joyinside_time.h"

#include "opus.h"

#include "ringbuf.h"

#include "board.h"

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
    JOYINSIDE_WAV_PLAYER_IDLE = 0,
    JOYINSIDE_WAV_PLAYER_PLAY = 1,
    JOYINSIDE_WAV_PLAYER_PAUSE,
    JOYINSIDE_WAV_PLAYER_CONTINUE,
    JOYINSIDE_WAV_PLAYER_STOP,
}wav_player_state_t;

typedef struct
{
    int running;

    QueueHandle_t wav_queue;
    QueueHandle_t pcm_queue;
    QueueHandle_t opus_queue;

    EventGroupHandle_t player_event;

    wav_player_state_t wav_player_state;

    StaticTask_t *pcm_tcb;
    StackType_t *pcm_stack;

    StaticTask_t *opus_tcb;
    StackType_t *opus_stack;
    
} joyinside_player_handle_t;

#define PCM_OUT_EVENT_ID (0x01 << 0)
#define WAV_OUT_EVENT_ID (0x01 << 1)
#define OPUS_OUT_EVENT_ID (0x01 << 2)

static joyinside_player_handle_t *_global_player = NULL;

static void joyinside_stream_out_task(void *arg)
{
    int16_t* buffer = malloc(PLAY_FRAME_SIZE * sizeof(unsigned char));
    if (!buffer) {
        joyinside_log_err("OOM at alloc strem out task.");
        vTaskDelete(NULL);
        return;
    }
    int play = 0;
    while(_global_player->running) {
        if ((uxQueueMessagesWaiting(_global_player->pcm_queue) >= 5)) {
            while (uxQueueMessagesWaiting(_global_player->pcm_queue) > 0) {
                memset(buffer, 0x00, PLAY_FRAME_SIZE);
                xQueueReceive(_global_player->pcm_queue, buffer, 0);
                //esp_audio_play(buffer, PLAY_FRAME_SIZE, 0);
                board_output_data(buffer, PLAY_FRAME_SIZE);
                play = 0;
            }
        } else {
            #if 0
            if (play < 5) {
                memset(buffer, 0x00, PLAY_FRAME_SIZE);
                //esp_audio_play(buffer, PLAY_FRAME_SIZE, 0);
                board_output_data(buffer, PLAY_FRAME_SIZE);
                play++;
            } {
                vTaskDelay(PLAY_FRAME_SIZE_MS/portTICK_PERIOD_MS);
            } 
            #else
            vTaskDelay(PLAY_FRAME_SIZE_MS/portTICK_PERIOD_MS);
            #endif

        }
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
    int16_t* buffer = heap_caps_malloc(PLAY_FRAME_SIZE * sizeof(unsigned char), MALLOC_CAP_SPIRAM);
    if (!buffer) {
        joyinside_log_err("OOM at alloc stream out buffer.");
        vTaskDelete(NULL);
        return;
    }
    int errcode = 1;
    #define DECODEC_RATE 16000
    #define DECODE_CHANNEL 1

    //unsigned char *opus_buff = (unsigned char *)buffer + PLAY_FRAME_SIZE;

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
    while(_global_player->running) {
        if (xQueueReceive(_global_player->opus_queue, &opus_data, portMAX_DELAY) == pdPASS) {
            memset(buffer, 0x00, PLAY_FRAME_SIZE);
            ret = opus_decode(decoder, opus_data->data, opus_data->len, buffer, PLAY_FRAME_SIZE, 0);
            if (ret > 0) {
                //rb_write(player->pcm_data, (char *)buffer, PLAY_FRAME_SIZE, 200/portTICK_PERIOD_MS);
                xQueueSend(_global_player->pcm_queue, buffer, portMAX_DELAY);
            }
            free(opus_data);
            opus_data = NULL;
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


static void joyinside_stream_play_wav_file_task(void *arg)
{
    char *filename = NULL;
    int channels = CODEC_CHANNEL, size = 0;
    int sample_rate = CODEC_SAMPLE_RATE;
    void *wav_decoder = NULL;

    unsigned char* buffer = malloc(PLAY_FRAME_SIZE * sizeof(unsigned char));
    if (!buffer) {
        joyinside_log_err("OOM at alloc file play buffer.\n");
        vTaskDelete(NULL);
        return;
    }

    while(_global_player->running) {

        if (xQueueReceive(_global_player->wav_queue, &filename, portMAX_DELAY) == pdPASS) {
            wav_decoder = wav_decoder_open(filename);
            if (wav_decoder == NULL) {
               joyinside_log_err("wav file(%s) open failed.\n", filename);
               continue;
            } 

            channels = wav_decoder_get_channel(wav_decoder);
            sample_rate = wav_decoder_get_sample_rate(wav_decoder);
            joyinside_log_debug("start to play %s, channels:%d, sample rate:%d \n", filename, channels, sample_rate );
        
            _global_player->wav_player_state = JOYINSIDE_WAV_PLAYER_PLAY;
            while (wav_decoder != NULL) {
                switch (_global_player->wav_player_state) {
                case JOYINSIDE_WAV_PLAYER_PLAY:
                case JOYINSIDE_WAV_PLAYER_CONTINUE:
                {
                    size = wav_decoder_run(wav_decoder, buffer, PLAY_FRAME_SIZE);
                    if (size < PLAY_FRAME_SIZE) {
                        memset(buffer + size, 0, PLAY_FRAME_SIZE - size);
                        wav_decoder_close(wav_decoder);
                        wav_decoder = NULL;
                    }
                    xQueueSend(_global_player->pcm_queue, buffer, 200/portTICK_PERIOD_MS);
                }
                break;
                case JOYINSIDE_WAV_PLAYER_STOP:
                    if (wav_decoder) {
                        wav_decoder_close(wav_decoder);
                        wav_decoder = NULL;
                    }
                    break;
                default:
                    vTaskDelay(16 / portTICK_PERIOD_MS);
                    break;
                }
            }
            _global_player->wav_player_state = JOYINSIDE_WAV_PLAYER_IDLE;
        }
    }
    if (buffer) {
        free(buffer);
    }
    joyinside_log_info("Wav player task end.\n");
    vTaskDelete(NULL);
    return;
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
    _global_player->wav_queue = xQueueCreateWithCaps(2, sizeof(char *), MALLOC_CAP_SPIRAM);
    if (!_global_player->wav_queue ) {
        joyinside_log_info("Create opus queue error.");
        return JOYINSIDE_ERR_NO_MEM;
    }
    _global_player->opus_queue = xQueueCreateWithCaps(30, sizeof(struct opus_data *), MALLOC_CAP_SPIRAM);
    if (!_global_player->opus_queue ) {
        joyinside_log_info("Create opus queue error.");
        return JOYINSIDE_ERR_NO_MEM;
    }
    _global_player->pcm_queue = xQueueCreateWithCaps(5, PLAY_FRAME_SIZE, MALLOC_CAP_SPIRAM);
    if (!_global_player->pcm_queue) {
        joyinside_log_info("Create opus queue error.");
        return JOYINSIDE_ERR_NO_MEM;
    }

    #define OPUS_STACK_SIZE (64*1024)
    _global_player->opus_stack = (StackType_t *)heap_caps_malloc(
                                    OPUS_STACK_SIZE * sizeof(StackType_t),
                                    MALLOC_CAP_SPIRAM);
    
    if (!_global_player->opus_stack) {
        joyinside_log_info("OOM at alloc opus task stack(%d).", OPUS_STACK_SIZE);
        return JOYINSIDE_ERR_NO_MEM;
    }
    #define PCM_STACK_SIZE (8*1024)
    _global_player->pcm_stack = (StackType_t *)heap_caps_malloc(
                                    PCM_STACK_SIZE * sizeof(StackType_t),
                                    MALLOC_CAP_SPIRAM);

    if (!_global_player->pcm_stack) {
        joyinside_log_info("OOM at alloc pcm task stack(%d).", PCM_STACK_SIZE);
        return JOYINSIDE_ERR_NO_MEM;
    }

    _global_player->pcm_tcb = (StaticTask_t *)malloc(sizeof(StaticTask_t)*2);
    if (!_global_player->pcm_tcb ) {
        joyinside_log_info("OOM at alloc pcm task tcb stack(%d).", PCM_STACK_SIZE);
        return JOYINSIDE_ERR_NO_MEM;
    }
    _global_player->opus_tcb = _global_player->pcm_tcb + 1;

    _global_player->wav_player_state = JOYINSIDE_WAV_PLAYER_IDLE;
    _global_player->running = 1;

    #if 0
    ret = xTaskCreatePinnedToCore(joyinside_stream_out_task, "stream_out", 2 * 1024, (void*)_global_player, 12, NULL, 1);
    if (ret != pdPASS) {
        joyinside_log_err("xTaskCreatePinnedToCore Player task error.");
        free(_global_player);
        return JOYINSIDE_ERR_FAIL;
    }
    #else
    if (xTaskCreateStaticPinnedToCore(joyinside_stream_out_task, "pcm_o", 
            PCM_STACK_SIZE, NULL, 12, _global_player->pcm_stack, _global_player->pcm_tcb, 1) == NULL) {
            joyinside_log_err("Create stream out task error.");
            return JOYINSIDE_ERR_FAIL;
    }
    #endif


    //Must be 8K task
    #if 0
    ret = xTaskCreatePinnedToCore(joyinside_stream_opus_decoder_task, "opus_d", 8 * 1024, (void*)_global_player, 9, NULL, 1);
    if (ret != pdPASS) {
        joyinside_log_err("xTaskCreatePinnedToCore Player task error.");
        free(_global_player);
        return JOYINSIDE_ERR_FAIL;
    }
    #else
    if (xTaskCreateStaticPinnedToCore(joyinside_stream_opus_decoder_task, "opus_d", 
            OPUS_STACK_SIZE, NULL, 9, _global_player->opus_stack, _global_player->opus_tcb, 1) == NULL) {
            joyinside_log_err("Create opus decode task error.");
            return JOYINSIDE_ERR_FAIL;
    }
    #endif

    if (xTaskCreatePinnedToCore(joyinside_stream_play_wav_file_task, "wav_p", 8 * 1024, (void*)_global_player, 11, NULL, 1) != pdPASS) {
        joyinside_log_err("xTaskCreatePinnedToCore Create play wav file task error.");
        return JOYINSIDE_ERR_FAIL;
    }

    return JOYINSIDE_OK;
}

joyinside_err_t joyinside_player_play_wav_file(char *file_name)
{
    if (_global_player->wav_player_state != JOYINSIDE_WAV_PLAYER_IDLE) {
        _global_player->wav_player_state = JOYINSIDE_WAV_PLAYER_STOP;
    }
    if (xQueueSend(_global_player->wav_queue, &file_name, 200/portTICK_PERIOD_MS) == ESP_OK) {
        return JOYINSIDE_OK;
    }    
    return JOYINSIDE_ERR_BUSY;
}

static uint16_t __index = 0;
int joyinside_player_play_opus(unsigned char *buf, int len)
{
    //joyinside_log_debug(">>>>>>>start player pcm.");
    if (!buf || len <= 0) {
        return JOYINSIDE_ERR_INVALID_ARG;
    }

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
    _global_player->wav_player_state =  JOYINSIDE_WAV_PLAYER_STOP;
    _global_player->running = 0;
    
    return;
}


int joyinside_player_state() 
{
    return _global_player->wav_player_state;
}

int joyinside_player_stop() 
{
    //rb_reset(_global_player->pcm_data);
    return JOYINSIDE_OK;
}

int joyinside_player_pause()
{
    if (_global_player->wav_player_state == JOYINSIDE_WAV_PLAYER_PLAY ) {
        _global_player->wav_player_state = JOYINSIDE_WAV_PLAYER_PAUSE;
        return JOYINSIDE_OK;
    }
    return JOYINSIDE_ERR_FAIL;
    
}

int joyinside_player_conitnue()
{
    if (_global_player->wav_player_state ==  JOYINSIDE_WAV_PLAYER_PAUSE) {
        _global_player->wav_player_state = JOYINSIDE_WAV_PLAYER_PLAY;
        return JOYINSIDE_OK;
    }
    return JOYINSIDE_ERR_FAIL;
}

#if 0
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
#endif
