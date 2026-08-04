/*
 * iot_us673_ota.h — US673 firmware upgrade over CIAS (UART2).
 *
 * Second stage of a combined-firmware network OTA: after joyinside_ota has
 * downloaded the US673 image into the "us673_ota" partition, this engine pushes
 * it to the US673 chip frame-by-frame over the CIAS 0x05xx command range (via
 * drv_us673's raw-frame bridge) and reboots on success.
 *
 * Registered as joyinside_ota's us673-start callback (joyinside_ota_register_us673_ota),
 * and registers its own inbound-frame handler with drv_us673 at init. Ported 1:1
 * from the reference (temp_code/main/uart_protocol/cias_ota.c): the 1020-byte
 * packet size and the retry/timeout budgets are preserved verbatim (kb lessons
 * #16 double-producer guard, #17 packet-size bound-check).
 */

#ifndef __IOT_US673_OTA_H__
#define __IOT_US673_OTA_H__

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Register the CIAS OTA inbound-frame handler with drv_us673
 *
 * @note   Call once at service init, before any OTA can be triggered.
 */
void iot_us673_ota_init(void);

/**
 * @brief  Start pushing the us673_ota partition to the US673 chip over CIAS
 *
 * @note   Signature matches joyinside_ota's us673_ota_start_fn so it can be
 *         registered via joyinside_ota_register_us673_ota(). Spawns a worker task and
 *         returns immediately; the device reboots when the push finishes.
 *
 * @param[in]  mcu_size  US673 firmware size in bytes (from the combined header)
 */
void iot_us673_ota_start(uint32_t mcu_size);

/**
 * @brief  Whether a US673 CIAS OTA push is in progress
 *
 * @note   The second half of the combined-OTA in-progress guard: pair it with
 *         joyinside_ota_is_running() (which only covers the ESP32 download phase) so a
 *         duplicate OTA action is rejected across the whole lifecycle (lesson #16).
 */
bool iot_us673_ota_is_running(void);

#ifdef __cplusplus
}
#endif

#endif /* __IOT_US673_OTA_H__ */
