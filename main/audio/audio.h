
#ifndef _J_AUIOD_H
#define _J_AUDIO_H

#include <stdint.h>

#include <stdbool.h>

void audio_finish();
int audio_init();

bool app_audio_play_prompt_wav(const char *uri);
bool app_audio_play(uint8_t *bin, int len);
bool app_audio_play_mp3(const char *uri);
bool app_audo_play_mp3_stop();
void app_audio_pcm_out_reset();

void app_audio_play_reset();
void app_audio_record_reset();

#define joyinside_player_play_wav_file app_audio_play_prompt_wav

#endif