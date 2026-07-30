
#ifndef _JOYINSIDE_MUTEX_H
#define _JOYINSIDE_MUTEX_H

#include "esp_err.h"

typedef struct joyinside_mutex joyinside_mutex_t;

joyinside_mutex_t *joyinside_mutex_create();
void joyinside_mutex_destory(joyinside_mutex_t *mutex);
esp_err_t joyinside_mutex_lock(joyinside_mutex_t *mutex);
esp_err_t joyinside_mutex_unlock(joyinside_mutex_t *mutex);
esp_err_t joyinside_mutex_trylock(joyinside_mutex_t *mutex);

#endif
