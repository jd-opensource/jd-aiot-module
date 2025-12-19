#ifndef _JOYINSIDE_AFE_H
#define _JOYINSIDE_AFE_H

#include "joyinside_event.h"

#define JOYINSIDE_WAKEUP_EVENT 0x10000

void set_talk_status(int talk);
int get_talk_status();

void afe_init(joyinside_event_cb_t wake_up_process, void *wakeup_params);
void afe_finish();
int get_afe_auido(char *buf, int len, int timeout_ms);

#endif
