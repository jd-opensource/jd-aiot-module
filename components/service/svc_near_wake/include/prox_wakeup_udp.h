/* 近场唤醒仲裁的 UDP 通道：组播并比较 RMS。 */

#ifndef PROX_WAKEUP_UDP_H
#define PROX_WAKEUP_UDP_H

#include <stdbool.h>

/* 与 v1.6.0 近场唤醒设备群兼容的线协议，不可修改。 */
#define MULTICAST_GROUP_IP        "239.0.0.100"
#define MULTICAST_PORT            10086

/* UDP 仲裁检测窗口时长，单位为毫秒。 */
#define PROX_WAKEUP_DET_WINDOW_MS (300)

/* 设备类型用于 RMS 相同时决胜；本产品 S3_2 按产品决策与 S3 模组同权。 */
enum
{
    PROX_DEV_TYPE_S3_MODULE,
    PROX_DEV_TYPE_S3_2,
    PROX_DEV_TYPE_P2,
    PROX_DEV_TYPE_P5,
    PROX_DEV_TYPE_OTHERS,
};

/**
 * @brief 返回本机是否需要响应唤醒。
 * @param need_wakeup true 表示本机需要响应，false 表示本机保持静默。
 */
typedef void (*det_result_cb_t)(bool need_wakeup);

/**
 * @brief 初始化 UDP 仲裁通道。
 * @return 0 表示成功，负值表示失败。
 */
int prox_wakeup_udp_init(void);

int prox_wakeup_udp_deinit(void);

void prox_wakeup_udp_set_local_rms(int dev_type, bool net_avai, float rms);

int prox_wakeup_udp_start_det_window(det_result_cb_t cb);

#endif
