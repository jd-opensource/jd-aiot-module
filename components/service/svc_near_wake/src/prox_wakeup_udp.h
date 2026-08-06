#ifndef PROX_WAKEUP_UDP_H
#define PROX_WAKEUP_UDP_H

#include <stdbool.h>

/* Wire contract with the v1.6.0 prox_wakeup fleet — do not change. */
#define MULTICAST_GROUP_IP  "239.0.0.100"
#define MULTICAST_PORT      10086

#define PROX_WAKEUP_DET_WINDOW_MS (300)

/* Device-type weighting (tie-break on equal RMS). S3_2 is this product line:
   same weight as the S3 module per product decision. */
enum {
    PROX_DEV_TYPE_S3_MODULE,
    PROX_DEV_TYPE_S3_2,
    PROX_DEV_TYPE_P2,
    PROX_DEV_TYPE_P5,
    PROX_DEV_TYPE_OTHERS,
};

typedef void (*det_result_cb_t)(bool need_wakeup);

int prox_wakeup_udp_init(void);
int prox_wakeup_udp_deinit(void);
void prox_wakeup_udp_set_local_rms(int dev_type, bool net_avai, float rms);
int prox_wakeup_udp_start_det_window(det_result_cb_t cb);

#endif
