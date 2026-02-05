#ifndef __AIR_CONDITIONER_H__
#define __AIR_CONDITIONER_H__

#include "esp_err.h"
#include <stdbool.h>

typedef struct timer_prop{
    uint32_t timestamp_sec;
    uint32_t countdown_sec;
    uint32_t timer_id;
    uint32_t piid;
    bool on_off;
    bool valid;
    bool is_countdown;
} timer_prop_t;

#define TIMER_PROP_MAX_NUM          25

int air_conditioner_set_timer(uint32_t piid, uint32_t timestamp, uint32_t countdown_sec, bool on_off, bool valid);


timer_prop_t *air_conditioner_get_timer(uint32_t piid);

esp_err_t ac_timer_init(void);

int set_timer_props(void);

int get_timer_props(void);

int timer_props_reset(void);


#endif