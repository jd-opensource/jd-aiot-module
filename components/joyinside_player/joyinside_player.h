
#ifndef _JOYINSIDE_PLAYER_H
#define _JOYINSIDE_PLAYER_H

struct opus_header {
    char name[4];
    uint16_t index;
    uint16_t len;
};

#define OPUS_NAME "OPUS"

#include "joyinside_err.h"
joyinside_err_t joyinside_player_init();
joyinside_err_t joyinside_player_play_wav_file(char *file_name);
int joyinside_player_play_opus(unsigned char *buf, int len);
void joyinside_player_finish();

joyinside_err_t joyinside_player_state();
joyinside_err_t joyinside_player_stop();
joyinside_err_t joyinside_player_pause();

joyinside_err_t joyinside_player_conitnue();

void joyinside_player_pcm_reset();
void joyinside_player_opus_reset();
void joyinside_player_audio_reset();

void joyinside_player_increase_vol(void *handle);
void joyinside_player_decrease_vol(void *handle);

void joyinside_player_play_pcm(uint8_t *data, int len);

#endif