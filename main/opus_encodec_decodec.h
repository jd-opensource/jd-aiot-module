
#ifndef _OPUS_ENCODEC_DECODEC_H
#define _OPUS_ENCODEC_DECODEC_H

QueueHandle_t opus_get_encodec_queue();

int opus_decodec_frame(uint8_t *data, int len);
void opus_decodec_reset();

int opus_encode_pcm(uint8_t *pcm, int len);

int opus_encode_pcm_reset();
void opus_encodec_queue_reset();


void opus_deinit();
int opus_init();

int opus_encode_start();
int opus_encode_stop();

int opus_decode_start();
int opus_decode_stop();

int opus_get_decode_count();

#endif
