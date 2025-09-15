#include <string.h>

#include "ring_buf.h"
#include "ima_adpcm_codec.h"
#include "voice.h"
#include "hal_log.h"

ima_adpcm_decoder_state_t decoder;
ring_buffer_handle_t ringbuffer;

void voice_notify_handler(uint16_t conn_handle, uint16_t char_handle, 
                                    const uint8_t *data, uint16_t len)
{
    hal_log_info("voice notify handler: conn_id = %d, char_handle = %d, len = %d", conn_handle, char_handle, len);

    voice_notify_prop_t voice_notify_data;
    voice_notify_data.len = data[1] << 8 | data[0];
    voice_notify_data.type = data[2];
    if (voice_notify_data.type == VOICE_GATT_DATA_REPORT) {
        uint8_t voice_adpcm_data[200] = {0};
        memcpy(voice_adpcm_data, data + 3, sizeof(voice_adpcm_data)/sizeof(uint8_t));
        bool ret = ring_buffer_write(ringbuffer, voice_adpcm_data, VOICE_GATT_DATA_LEN);
        if (ret == false) {
            hal_log_err("failed to write to ring buffer Timeout");
        }
    } else if (voice_notify_data.type == VOICE_GATT_END_REPORT) {
        uint8_t *end_data = (uint8_t *)VOICE_GATT_END_DATA;
        bool ret = ring_buffer_write(ringbuffer, end_data, VOICE_GATT_END_DATA_LEN);
        if (ret == false) {
            hal_log_err("Failed to write to ring buffer");
        }
    }
}

void audio_consumer_task(void *pv_parameters)
{
    const size_t process_size = VOICE_GATT_DATA_LEN;
    uint8_t audio_data[process_size];
    int16_t *decoded_pcm = malloc(4000);

    if (decoded_pcm == NULL) {
        hal_log_err("Failed to allocate memory for decoded_pcm");
        vTaskDelete(NULL);
        return;
    }

    int frame_index = 0;
    while (1) {
        int read_len = ring_buffer_read(ringbuffer, audio_data);
        if (read_len <= 0) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        if ((read_len == VOICE_GATT_END_DATA_LEN) && 
            (strncmp((char *)audio_data, VOICE_GATT_END_DATA, VOICE_GATT_END_DATA_LEN) == 0)) {
                hal_log_info("audio_finish_event_send");
                // audio_finish_event_send();
                continue;
            }
        size_t decoded_samples = 0;
        ima_adpcm_error_t ret = ima_adpcm_decoder_reset(&decoder);
        if (ret != IMA_ADPCM_SUCCESS) {
            hal_log_err("Decoder init failed: %d", ret);
            continue;
        }

        ret = ima_adpcm_decode(&decoder, 
                                audio_data,
                                read_len,
                                (uint8_t *)decoded_pcm + frame_index * 800,
                                4000 - (frame_index *800),
                                &decoded_samples);
        if (ret == IMA_ADPCM_SUCCESS) {
            frame_index ++;
            if (frame_index >= 1) {
                // aduio_message_send();
                frame_index = 0;
            }
        }
    }

    if (decoded_pcm) {
        free(decoded_pcm);
        decoded_pcm = NULL;
    } 
    vTaskDelete(NULL);
}

void voice_process_handler(void)
{
    // 初始化解码器
    ima_adpcm_error_t adpcm_err = ima_adpcm_decoder_init(&decoder);
    if (adpcm_err != IMA_ADPCM_SUCCESS) {
        hal_log_err("Decoder init failed: %d", adpcm_err);
        return;
    }

    // 创建环形缓冲区
    ringbuffer = ring_buffer_init(40);
    if (ringbuffer == NULL) {
        hal_log_err("Failed to create ring buffer");
        return;
    }

    xTaskCreate(audio_consumer_task, "audio_consumer_task", 4096, NULL, 5, NULL);
}