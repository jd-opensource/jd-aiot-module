/*
 * iot_us673_ota.h — US673 firmware upgrade over CIAS (UART2).
 * Pushes the downloaded us673_ota partition image to the US673 chip frame by
 * frame over CIAS 0x05xx and reboots on success. Runs in its own worker task.
 */

#ifndef __IOT_US673_OTA_H__
#define __IOT_US673_OTA_H__

#include <stdint.h>
#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Register the CIAS OTA inbound-frame handler with drv_us673.
 * @note  Call once at service init, before any OTA can be triggered.
 */
void iot_us673_ota_init(void);

/**
 * @brief Start pushing the us673_ota partition to the US673 chip over CIAS.
 * @note  Signature matches joyinside_ota's us673_ota_start_fn. Spawns a worker
 *        task and returns immediately; the device reboots when the push finishes.
 * @param[in] mcu_size US673 firmware size in bytes (from the combined header)
 * @return ESP_OK once the worker owns the channel, otherwise a startup error
 */
esp_err_t iot_us673_ota_start(uint32_t mcu_size);

/**
 * @brief Whether a US673 CIAS OTA push is in progress.
 * @note  Pairs with joyinside_ota_is_running() so a duplicate OTA action is
 *        rejected across the whole combined-OTA lifecycle.
 */
bool iot_us673_ota_is_running(void);

#ifdef __cplusplus
}
#endif

#endif /* __IOT_US673_OTA_H__ */
