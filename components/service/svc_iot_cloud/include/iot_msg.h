/*
 * iot_msg.h — xiot 控制链路回调，包括消息分派和连接状态处理。
 * 两个回调均在 xcp_client 工作线程中执行，而非事件泵任务。
 */

#pragma once

#include "xcp_client.h"

#ifdef __cplusplus
extern "C"
{
#endif

    /**
     * @brief 分派 xcp_client 收到的消息（xcp_msg_cb_t）。
     * @param[in] ctx xcp_client 内部上下文；不使用，响应通过 param 发送。
     * @param[in] msg 已解析的云端入站消息。
     * @param[in] param 注册通知时传入的 xcp_client 句柄。
     * @return 无返回值。
     */
    void iot_msg_dispatch(void *ctx, xiot_cloud_msg_t *msg, void *param);

    /**
     * @brief 处理 xcp_client 连接状态变化（xcp_connect_evt_cb_t）。
     * @param[in] param 注册通知时传入的 xcp_client 句柄。
     * @param[in] is_connect 非零表示链路已连接，零表示链路已断开。
     * @return 无返回值。
     */
    void iot_connect_cb(void *param, int is_connect);

#ifdef __cplusplus
}
#endif
