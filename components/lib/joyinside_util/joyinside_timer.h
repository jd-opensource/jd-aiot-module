
#ifndef _JOYINSIDE_TIMER_H
#define _JOYINSIDE_TIMER_H

#include <stdint.h>

#include "esp_err.h"

typedef struct joyinside_timer joyinside_timer_t;
typedef void (*joyinside_timer_timeout_fn)(joyinside_timer_t *, void *);


esp_err_t joyinside_timer_init(void);
void joyinside_timer_deinit();

esp_err_t joyinside_timer_start(joyinside_timer_t *timer, uint64_t delay_ms);
void joyinside_timer_free(joyinside_timer_t *timer);
esp_err_t joyinside_timer_stop(joyinside_timer_t *timer);
esp_err_t joyinside_timer_reset(joyinside_timer_t *timer, uint64_t delay_ms);

joyinside_timer_t *joyinside_timer_create(char *name,
        uint64_t delay_ms, joyinside_timer_timeout_fn fn, void *params);

void joyinside_timer_debug_check();

#endif