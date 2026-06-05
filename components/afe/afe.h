#ifndef _JOYINSIDE_AFE_H
#define _JOYINSIDE_AFE_H

#include <stdint.h>

void set_capture_status(uint16_t talk);
int get_capture_status();

void afe_enable(bool enable);

enum {
    AFE_STATUS_VAD_WAKEUPE = 1,
    AFE_STATUS_VAD_SILENCE = 2,
};

typedef void (*afe_status_cb_t)(int status, void *user_ptr);

void afe_init(afe_status_cb_t status_cb, void *user_ptr);
void afe_finish();

void afe_vad_silence_time(); //VAD_SILENCE

int get_afe_audio(char *buf, int len, int timeout_ms);

void afe_audio_reset();
int get_afe_data_size();

void afe_audio_enable();
void afe_audio_disable();

int afe_audio_event_clear();
int afe_audio_event_wait();
int afe_audio_event_wakeup();

#endif
