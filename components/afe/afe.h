#ifndef _JOYINSIDE_AFE_H
#define _JOYINSIDE_AFE_H


#include "joyinside_event.h"

#define JOYINSIDE_WAKEUP_EVENT 0x10000

void afe_init(joyinside_event_cb_t wake_up_process, void *wakeup_params);
void afe_finish();

#endif
