/*
 * Opus 上行发送任务：循环调用 drv_us673_recv_encode() 接收帧，连接且会话
 * 就绪时通过 ai_ws_client_send_bin() 转发，否则丢弃已取出的帧。
 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

    /**
     * @brief 创建 Opus 上行发送任务
     *
     * @note 任务运行期间再次调用将返回 ESP_ERR_INVALID_STATE。
     *
     * @return ESP_OK、ESP_ERR_INVALID_STATE、ESP_ERR_NO_MEM 或任务创建错误码
     */
    esp_err_t ai_uplink_init(void);

#ifdef __cplusplus
}
#endif
