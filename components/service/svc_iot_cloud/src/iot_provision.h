/*
 * iot_provision.h — xiot 设备证书激活。
 * 使用一次性 cert_token 依次获取公共配置、设备证书和私钥，
 * 将长期凭据持久化到 NVS。
 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 确保 xiot 设备证书、私钥和接入点 URL 可用。
 * @note 未配网时阻塞执行“公共配置 → 设备证书”激活链，并删除已消费的 cert_token；
 *       HTTPS 会阻塞，必须从任务调用，不得从事件回调调用。
 * @return 调用后证书材料齐备时返回 ESP_OK
 */
esp_err_t iot_provision_ensure_cert(void);

#ifdef __cplusplus
}
#endif
