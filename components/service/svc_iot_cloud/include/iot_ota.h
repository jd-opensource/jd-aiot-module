/* 向 xiot 云端上报组合固件 OTA 进度和结果。 */

#ifndef __IOT_OTA_H__
#define __IOT_OTA_H__

#include "joyinside_ota.h"                                 /* ota_cb_t 签名和 OTA_STATE_* 状态码 */

#include <stdint.h>

#include "xiot_protocol.h"                                 /* xiot_props_t */

#ifdef __cplusplus
extern "C"
{
#endif

/* 解析后的 xiot OTA 参数，由网络 OTA 和 XMODEM 桥接流程共享。 */
#define IOT_OTA_URL_MAX_LEN                                (256)
#define IOT_OTA_VERSION_MAX_LEN                            (32)
#define IOT_OTA_TYPE_MAX_LEN                               (16)
#define IOT_OTA_FIRMWARE_NAME_MAX_LEN                      (64)
#define IOT_OTA_MD5_MAX_LEN                                (32)
#define IOT_OTA_SHA256_MAX_LEN                             (64)

typedef struct
{
    char url[IOT_OTA_URL_MAX_LEN + 1];                     /* 固件下载地址。 */
    char version[IOT_OTA_VERSION_MAX_LEN + 1];             /* 目标固件版本。 */
    char md5[IOT_OTA_MD5_MAX_LEN + 1];                     /* 固件 MD5 摘要。 */
    char sha256[IOT_OTA_SHA256_MAX_LEN + 1];               /* 固件 SHA-256 摘要。 */
    char type[IOT_OTA_TYPE_MAX_LEN + 1];                   /* 固件目标类型。 */
    char fireware_path[IOT_OTA_FIRMWARE_NAME_MAX_LEN + 1]; /* 本地固件路径。 */
    uint32_t crc32;                                        /* 固件 CRC32 校验值。 */
    uint32_t fireware_size;                                /* 固件字节数。 */
} xiot_ota_param_t;

int xiot_check_ota_message(xiot_props_t *p, xiot_ota_param_t *param);

void iot_ota_state_report(void *usr_data, int ota_state, int result, int percent);

void iot_ota_set_firm_ver(const char *ver);

#ifdef __cplusplus
}
#endif

#endif /* __IOT_OTA_H__ */
