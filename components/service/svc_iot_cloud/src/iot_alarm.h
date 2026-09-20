/*
 * iot_alarm.h — SIID 147 云端闹钟物模型私有接口。
 * 模块独占 24 个闹钟槽位的内存状态、Flash 读写和 cron 调度。
 */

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

/**
 * @brief 初始化闹钟状态、Flash 数据、cron 调度和播放工作任务。
 * @return 成功返回 ESP_OK；重复初始化、存储或资源创建失败时返回对应错误。
 */
esp_err_t iot_alarm_init(void);

/**
 * @brief 向指定云端客户端通知全部 24 个闹钟槽位。
 * @param[in] client xcp_client 客户端句柄。
 * @return 无。
 */
void iot_alarm_notify(void *client);

/**
 * @brief 以 COMBINATION 值填充指定闹钟槽位的读取结果。
 * @param[in] piid 外层闹钟属性标识，范围为 10..33。
 * @param[out] out 待读取结果；成功时持有须由 iot_alarm_combination_release() 释放的动态内存。
 * @return 无。
 */
void iot_alarm_prop_read_fill(uint32_t piid, xiot_prop_result_t *out);

/**
 * @brief 严格校验并原子写入指定闹钟槽位。
 * @param[in] piid 外层闹钟属性标识，范围为 10..33。
 * @param[in] val 包含 PIID 1..6 且字段完整、无重复的 COMBINATION 值。
 * @param[out] out 写入结果。
 * @return 无。
 */
void iot_alarm_prop_write(uint32_t piid, const xiot_prop_val_t *val, xiot_prop_result_t *out);

/**
 * @brief 释放本模块构造的闹钟 COMBINATION 值。
 * @param[in,out] val 待释放的组合值；NULL 或非组合值可安全传入。
 * @return 无。
 */
void iot_alarm_combination_release(xiot_prop_val_t *val);

#ifdef __cplusplus
}
#endif
