#ifndef PROX_WAKEUP_UDP_H
#define PROX_WAKEUP_UDP_H

#include <stdbool.h>

#define MULTICAST_GROUP_IP  "239.0.0.100"
#define MULTICAST_PORT      10086

#define PROX_WAKEUP_DET_WINDOW_MS (300)

enum {
    PROX_DEV_TYPE_S3_MODULE,
    PROX_DEV_TYPE_P2,
    PROX_DEV_TYPE_P5,
};

typedef void (*det_result_cb_t)(bool need_wakeup);

int prox_wakeup_udp_init(void);
int prox_wakeup_udp_deinit(void);

void prox_wakeup_udp_set_local_rsm(int dev_type, bool net_avai, float rsm);
int prox_wakeup_udp_start_det_window(det_result_cb_t cb);
#endif
