#ifndef __TIMESTAMP_CALC_H__
#define __TIMESTAMP_CALC_H__

#ifdef __cplusplus
extern "C" {
#endif

int timestamp_calc(uint64_t receive, uint64_t transmit);

int timestamp_set(uint64_t timestamp);

void time_sync_timer_create(void);

void time_sync_timer_delete(void);




#ifdef __cplusplus
}
#endif

#endif