/* xiot 控制链路回调：消息分派和连接状态处理。 */

#pragma once

#include "xcp_client.h"

#ifdef __cplusplus
extern "C"
{
#endif

    void iot_msg_dispatch(void *ctx, xiot_cloud_msg_t *msg, void *param);

    void iot_connect_cb(void *param, int is_connect);

#ifdef __cplusplus
}
#endif
