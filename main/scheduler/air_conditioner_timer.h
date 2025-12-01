#ifndef __AIR_CONDITIONER_H__
#define __AIR_CONDITIONER_H__

typedef struct timer_prop{
    uint32_t timestamp_sec;
    uint32_t countdown_sec;
    uint32_t timer_id;
    bool on_off;
    bool valid;
    bool is_countdown;
} timer_prop_t;

int air_conditioner_set_timer(uint32_t piid, uint32_t timestamp, uint32_t countdown_sec, bool on_off, bool valid);


timer_prop_t *air_conditioner_get_timer(uint32_t piid);


#endif