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

void iot_us673_ota_init(void);

esp_err_t iot_us673_ota_start(uint32_t mcu_size);

bool iot_us673_ota_is_running(void);

#ifdef __cplusplus
}
#endif

#endif /* __IOT_US673_OTA_H__ */
