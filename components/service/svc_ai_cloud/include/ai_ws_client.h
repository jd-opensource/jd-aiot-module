/* AI 对话 WebSocket 客户端：管理签名连接、链路状态和消息发送。 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

esp_err_t ai_ws_client_connect(void);

esp_err_t ai_ws_client_disconnect(void);

bool ai_ws_client_is_connected(void);

bool ai_ws_client_is_active(void);

esp_err_t ai_ws_client_send_bin(const uint8_t *data, int len);

esp_err_t ai_ws_client_send_text(const char *text, int len);

#ifdef __cplusplus
}
#endif
