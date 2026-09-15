/* 通过 CIAS 将 us673_ota 分区固件传输到 US673。 */

#ifndef __IOT_US673_OTA_H__
#define __IOT_US673_OTA_H__

#include <stdint.h>
#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

/**
 * @brief 注册 OTA 响应处理器并恢复未完成的升级。
 * @return 无。
 */
void iot_us673_ota_init(void);

/**
 * @brief 接管 OTA 通道并创建 US673 固件传输任务。
 * @param[in] mcu_size 待传输 US673 固件的字节数。
 * @return 成功返回 ESP_OK；状态冲突、资源不足或通道接管失败时返回对应错误。
 */
esp_err_t iot_us673_ota_start(uint32_t mcu_size);

/**
 * @brief 查询 US673 OTA 是否正在运行。
 * @return 正在运行返回 true，否则返回 false。
 */
bool iot_us673_ota_is_running(void);

#ifdef __cplusplus
}
#endif

#endif /* __IOT_US673_OTA_H__ */
