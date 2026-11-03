/* 云端闹钟（SIID 147）：24 个槽位的内存状态、Flash 读写和 cron 调度。 */

#pragma once

#include <stdint.h>

#include "esp_err.h"
#include "xcp_client.h"

#ifdef __cplusplus
extern "C"
{
#endif

#define IOT_ALARM_SLOT_COUNT   24U  /* 闹钟固定槽位数量。 */
#define IOT_ALARM_CRON_MAX_LEN 63U  /* cron 文本最大有效字节数，不含 NUL。 */
#define IOT_ALARM_TEXT_MAX_LEN 255U /* 提醒文本最大有效字节数，不含 NUL。 */

esp_err_t iot_alarm_init(void);

void iot_alarm_notify(void *client);

void iot_alarm_prop_read_fill(uint32_t piid, xiot_prop_result_t *out);

void iot_alarm_prop_write(uint32_t piid, const xiot_prop_val_t *val, xiot_prop_result_t *out);

void iot_alarm_combination_release(xiot_prop_val_t *val);

#ifdef __cplusplus
}
#endif
