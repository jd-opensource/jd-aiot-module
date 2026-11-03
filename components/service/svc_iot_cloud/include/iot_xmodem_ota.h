/* 通过 AT UART 用 XMODEM 升级外部主机 MCU 固件。 */

#ifndef __IOT_XMODEM_OTA_H__
#define __IOT_XMODEM_OTA_H__

#include <stdbool.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* 不超过该大小的固件暂存于 1M 的 /mcu 分区并从文件发送；更大的固件必须流式透传。 */
#define MCU_FW_LOCAL_MAX_SIZE (1024 * 1024)

void iot_xmodem_ota_init(void);

int iot_xmodem_ota_start_at_protocol(void *user_data);

int iot_xmodem_ota_stream_start(void *user_data);

bool iot_xmodem_ota_is_running(void);

#ifdef __cplusplus
}
#endif

#endif /* __IOT_XMODEM_OTA_H__ */
