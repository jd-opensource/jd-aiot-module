/* xiot 设备证书激活接口。 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

/**
 * @brief 确保 xiot 设备证书、私钥和接入点 URL 可用。
 * @return 材料齐备返回 ESP_OK；缺少配网信息、内存不足或请求失败时返回对应错误。
 */
esp_err_t iot_provision_ensure_cert(void);

#ifdef __cplusplus
}
#endif
