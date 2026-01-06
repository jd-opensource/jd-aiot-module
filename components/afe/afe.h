#ifndef _JOYINSIDE_AFE_H
#define _JOYINSIDE_AFE_H

#include <stdint.h>
#include "joyinside_event.h"

#define JOYINSIDE_WAKEUP_EVENT 0x10000

void set_talk_status(uint8_t talk);
int get_talk_status();
void set_mic_status(uint8_t mic);

void afe_init(joyinside_event_cb_t wake_up_process, void *wakeup_params);
void afe_finish();
int get_afe_auido(char *buf, int len, int timeout_ms);
void afe_audio_reset();

#endif
