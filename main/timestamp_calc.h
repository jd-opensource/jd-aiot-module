#ifndef __TIMESTAMP_CALC_H__
#define __TIMESTAMP_CALC_H__

int timestamp_calc(uint64_t receive, uint64_t transmit);

int timestamp_set(uint64_t timestamp);

void time_sync_timer_create(void);

void time_sync_timer_delete(void);

#endif