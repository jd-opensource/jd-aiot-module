/*
 * iot_ota.h — 向 xiot 云端上报组合固件 OTA 进度和结果。
 * 回调以 ota_cb_t 传给 joyinside_ota_start()；每次状态转换均通过共享
 * xcp_client 句柄发送 AC_SRV_OTA 事件。
 */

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

/**
 * @brief 从 FIRM_INFO 组合属性提取 OTA 参数。
 * @note 根据 PIID 填充 version、md5、url、type、size 和 sha256；缺失字段保持原值。
 *       version、url、type、size 或 sha256 类型错误返回 -1，MD5 类型错误仅记录日志。
 * @param[in] p 组合属性的内部属性集合。
 * @param[out] param 解析后的参数。
 * @return 已出现字段均可接受时返回 0，否则返回 -1。
 */
int xiot_check_ota_message(xiot_props_t *p, xiot_ota_param_t *param);

/**
 * @brief 上报一次 OTA 状态转换（ota_cb_t）。
 * @note  在 joyinside_ota 的 ota_thread 中运行；控制云断开时不执行操作。
 * @param[in] usr_data 未使用，仅保留以匹配 ota_cb_t 签名。
 * @param[in] ota_state OTA_STATE_IN_PROGRESS、OTA_STATE_SUCCESS 或 OTA_STATE_FAIL。
 * @param[in] result OTA_STATE_RESULT_* 状态码，仅失败时使用。
 * @param[in] percent 下载百分比，仅进行中时使用。
 */
void iot_ota_state_report(void *usr_data, int ota_state, int result, int percent);

/**
 * @brief 设置 OTA 成功时上报的固件版本。
 * @note  应在 joyinside_ota_start() 前调用，版本保存在静态缓冲区中。
 * @param[in] ver 版本字符串，NULL 表示清空。
 */
void iot_ota_set_firm_ver(const char *ver);

#ifdef __cplusplus
}
#endif

#endif /* __IOT_OTA_H__ */
