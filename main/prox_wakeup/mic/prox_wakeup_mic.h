#ifndef PROX_WAKEUP_MIC_H
#define PROX_WAKEUP_MIC_H

#include <stdint.h>

int prox_wakeup_mic_init(void);
int prox_wakeup_mic_deinit(void);
void prox_wakeup_mic_update_volume(const int16_t *comb_mic_pcm, int samples, uint8_t chn_cnt);
float prox_wakeup_mic_get_fixed_rsm(void);

#endif
