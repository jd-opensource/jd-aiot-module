#ifndef _CIAS_OTA_H_
#define _CIAS_OTA_H_

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

esp_err_t us673_ota_start(uint32_t mcu_size);
bool us673_ota_resume_pending(void);
void cias_ota_on_rx_frame(uint16_t cmd, const uint8_t *data, uint16_t len);
bool us673_ota_is_running(void);

// 该命令是否属于US673 OTA帧段(0x05xx, 应转发给cias_ota处理)
bool cias_ota_owns_frame(uint16_t cmd);
// 是否OTA高频帧(数据/数据应答): OTA期间跳过其日志, 避免刷屏破坏进度条
bool cias_ota_is_progress_frame(uint16_t cmd);

#endif