#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"


#include "joyinside_log.h"
#include "joyinside_err.h"
#include "joyinside_time.h"

#include "audio.h"

#include "cias_uart_codec.h"



typedef struct audio{
    bool running;
    uint32_t seq;
}audio_t;

audio_t *_g_audio = NULL;

#define PLAY_FRAME_RATE             16000
#define PLAY_FRAME_BITS             16
#define PLAY_FRAME_MS               60
#define PLAY_FRAME_CHANNEL          1
#define PLAY_FRAME_BYTES            (((PLAY_FRAME_RATE) * (PLAY_FRAME_CHANNEL)) * (PLAY_FRAME_BITS) / 8 / 1000 * PLAY_FRAME_MS)

void audio_finish()
{
    if (_g_audio) {
        free(_g_audio);
        _g_audio = NULL;
    }
}

int audio_init()
{
    // US673 mode: audio play/record handled by US673 chip via UART
    _g_audio = (audio_t *)malloc(sizeof(audio_t));
    if (!_g_audio) {
        joyinside_log_err("OOM at alloc audio.");
        return JOYINSIDE_ERR_NO_MEM;
    }
    _g_audio->running = true;
    _g_audio->seq = 0;
    return JOYINSIDE_ERR_OK;
}

bool app_audio_asr_prompt()
{
    return cias_play_wav_prompt("file://v/d/s.wav", NULL);
}

bool app_audio_play_prompt_wav(const char *uri) 
{
    return cias_play_wav_prompt(uri, NULL);
}

bool app_audio_play(uint8_t *bin, int len)
{
    // US673 mode: audio play handled by US673 via CIAS protocol
    return false;
}

bool app_audo_play_mp3_stop()
{
    cias_message_send(BYLE_CODEC_NET_PLAY_STOP, DEF_FILL, 0, NULL);
    return true;
}

bool app_audio_play_mp3(const char *uri)
{
    // US673 mode: mp3 play should be handled by US673
    joyinside_log_info("MP3 play request: %s (routed to US673)", uri);
    return true;
}

void app_audio_pcm_out_reset()
{
    cias_play_data_reset();
}

void app_audio_play_reset()
{
    cias_play_data_reset();
}

void app_audio_record_reset()
{
    cias_encode_data_reset();
}