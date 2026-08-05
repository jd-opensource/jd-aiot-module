/*
 * iot_xmodem_ota.h — external-host (MCU) firmware OTA over the AT UART.
 * Announces a ready update (WRITE_OTA_START), then serves the image over
 * drv_at_uart's exclusive XMODEM mode when the host requests it (READ_OTA_START).
 *
 * Two serving modes:
 *  - firmware <= MCU_FW_LOCAL_MAX_SIZE: download to /mcu first, then serve the
 *    file (XMODEM-128, unchanged legacy path);
 *  - firmware > MCU_FW_LOCAL_MAX_SIZE: upgrade passthrough — the download is
 *    streamed straight into the XMODEM transfer (the /mcu partition cannot
 *    hold it), using XMODEM-1K (1024-byte blocks) for speed. The handshake
 *    frames then carry crc32=0 (the image CRC is only known after the download
 *    completes); the host should verify with the MD5 in the same frames.
 */

#ifndef __IOT_XMODEM_OTA_H__
#define __IOT_XMODEM_OTA_H__

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Firmware at or below this size is staged in the 1M /mcu partition and served
   from file; anything larger must use streaming passthrough. */
#define MCU_FW_LOCAL_MAX_SIZE  (1024 * 1024)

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
 * @brief Start an upgrade-passthrough MCU OTA (firmware > MCU_FW_LOCAL_MAX_SIZE).
 * @note  Launches the download worker (feeds a ring that the XMODEM transfer
 *        drains over UART1) and sends WRITE_OTA_START with crc32=0 (unknown
 *        until the download finishes; md5 is in the frame). Requires
 *        fireware_size > MCU_FW_LOCAL_MAX_SIZE. Runs on the caller's thread
 *        (xcp worker); the download worker and the AT handshake own the rest.
 * @param[in] user_data Heap xiot_ota_param_t*; ownership transferred on 0,
 *        retained on -1 (caller must free)
 * @return 0 on enqueue, -1 on bad argument / OOM / task or enqueue failure
 */
int iot_xmodem_ota_stream_start(void *user_data);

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
