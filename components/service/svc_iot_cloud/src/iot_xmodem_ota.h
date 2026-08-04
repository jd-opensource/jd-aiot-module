/*
 * iot_xmodem_ota.h — external-host (MCU) firmware OTA over the AT UART.
 * Announces a ready update (WRITE_OTA_START), then serves the image over
 * drv_at_uart's exclusive XMODEM mode when the host requests it (READ_OTA_START).
 */

#ifndef __IOT_XMODEM_OTA_H__
#define __IOT_XMODEM_OTA_H__

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Wire up the XMODEM-OTA seams (call once from svc_iot_cloud init).
 */
void iot_xmodem_ota_init(void);

/**
 * @brief Tell the external host that an MCU firmware update is ready.
 * @note  Sends WRITE_OTA_START; takes ownership of user_data (released in the
 *        response callback). Runs on the caller's thread (xcp worker).
 * @param[in] user_data Heap xiot_ota_param_t*; ownership transferred here
 * @return 0 on enqueue, -1 on bad argument (ownership NOT taken on -1)
 */
int iot_xmodem_ota_start_at_protocol(void *user_data);

/**
 * @brief Whether an external-host XMODEM OTA is in progress.
 * @note  True from WRITE_OTA_START until the transfer ends (async, outlives the
 *        triggering action). Callers starting any OTA or deleting the staged
 *        /mcu image must reject while true.
 */
bool iot_xmodem_ota_is_running(void);

#ifdef __cplusplus
}
#endif

#endif /* __IOT_XMODEM_OTA_H__ */
