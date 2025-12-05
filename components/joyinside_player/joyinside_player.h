
#ifndef _JOYINSIDE_PLAYER_H
#define _JOYINSIDE_PLAYER_H

#include "joyinside_err.h"
joyinside_err_t joyinside_player_init();
joyinside_err_t joyinside_player_play_wav_file(char *file_name);
int joyinside_player_play_pcm(unsigned char *buf, int len);
void joyinside_player_finish();

joyinside_err_t joyinside_player_state();
joyinside_err_t joyinside_player_stop();
joyinside_err_t joyinside_player_pause();

joyinside_err_t joyinside_player_conitnue();

void joyinside_player_increase_vol(void *handle);
void joyinside_player_decrease_vol(void *handle);


#endif