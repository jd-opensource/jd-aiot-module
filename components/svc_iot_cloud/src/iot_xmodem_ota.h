/*
 * iot_xmodem_ota.h — external-host (MCU) firmware OTA over the AT UART.
 *
 * The cloud-side orchestration of block B of the OTA line: when the xiot cloud
 * pushes a non-combined ("MCU") firmware, iot_msg downloads it to /mcu and calls
 * iot_xmodem_ota_start_at_protocol() to tell the external host over the AT UART
 * that an update is ready (WRITE_OTA_START). The host later requests the image
 * (READ_OTA_START); this module answers with the transfer parameters and hands
 * the UART to drv_at_uart's exclusive XMODEM mode, which streams the file. When
 * the transfer ends, drv_at_uart's completion callback reports the result to the
 * cloud from here.
 *
 * Clean-room port of the reference uart_protocol/xmodem_ota.c (send side) and the
 * protocol.c READ_OTA_START handler (receive side); the raw XMODEM transport
 * itself lives in drv_at_uart (block B4).
 */

#ifndef __IOT_XMODEM_OTA_H__
#define __IOT_XMODEM_OTA_H__

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Wire up the XMODEM-OTA seams
 *
 * @note   Call once from svc_iot_cloud init. Registers the READ_OTA_START host
 *         handler with svc_at_uart and the XMODEM completion callback with
 *         drv_at_uart.
 */
void iot_xmodem_ota_init(void);

/**
 * @brief  Tell the external host that an MCU firmware update is ready
 *
 * @note   Sends WRITE_OTA_START (firmware size / version / crc32 / md5) over the
 *         AT UART. Takes ownership of @p user_data (a heap xiot_ota_param_t): it
 *         is released in the response callback, whether the host acks or the send
 *         times out (drv_at_uart guarantees exactly one callback). Runs on the
 *         caller's thread (the xcp_client worker).
 *
 * @param[in]  user_data  Heap xiot_ota_param_t*; ownership transferred here
 *
 * @return 0 on enqueue, -1 on bad argument (ownership NOT taken on -1)
 */
int iot_xmodem_ota_start_at_protocol(void *user_data);

/**
 * @brief  Whether an external-host XMODEM OTA is in progress
 *
 * @note   True from when WRITE_OTA_START is sent until the transfer ends (or the
 *         host declines / the start-response fails). The transfer is asynchronous
 *         and outlives the action that triggered it — the host requests the image
 *         (READ_OTA_START) some time later — so callers about to start any OTA (or
 *         delete the staged /mcu image) must reject while this is true, or they
 *         would pull the file out from under an in-flight transfer (lesson #16).
 */
bool iot_xmodem_ota_is_running(void);

#ifdef __cplusplus
}
#endif

#endif /* __IOT_XMODEM_OTA_H__ */
