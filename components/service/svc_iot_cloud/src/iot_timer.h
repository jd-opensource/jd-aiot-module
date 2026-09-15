/*
 * iot_timer.h — 云端可配置的设备定时器与闹钟接口。
 * 固定 25 槽位表由单个工作任务调度并持久化至 NVS；触发时通过 AT UART
 * 通知 MCU 主机并向云端上报状态。
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "xcp_client.h"

#ifdef __cplusplus
extern "C"
{
#endif

/**
 * @brief 启动定时器任务并从 NVS 恢复持久化闹钟。
 * @note 由 svc_iot_cloud 初始化流程调用一次。
 * @return 成功返回 ESP_OK；已启动返回 ESP_ERR_INVALID_STATE；内存不足返回 ESP_ERR_NO_MEM。
 */
esp_err_t iot_timer_init(void);

/**
 * @brief 设置、更新或禁用一个定时器槽位。
 * @param[in] piid          XIOT_PIID_TIMER_1..24 或 XIOT_PIID_COUNTDOWN_TIMER
 * @param[in] timestamp     触发时间，单位为 Unix 时间戳秒
 * @param[in] countdown_sec 倒计时秒数，仅用于倒计时定时器
 * @param[in] on_off        触发时传给主机的开关状态
 * @param[in] valid         true 表示启用，false 表示禁用但保留槽位字段
 * @return 成功返回 0，piid 无效返回 -1
 */
int device_set_timer(uint32_t piid, uint32_t timestamp, uint32_t countdown_sec, bool on_off, bool valid);

/**
 * @brief 以 COMBINATION 值填充一个定时器槽位的属性读取结果。
 * @note 成功时 out->val 持有动态内存，须调用 iot_timer_combination_release() 释放；失败时设置结果状态。
 * @param[in]  piid 要读取的定时器 piid
 * @param[out] out  待填充的属性读取结果
 */
void iot_timer_prop_read_fill(uint32_t piid, xiot_prop_result_t *out);

/**
 * @brief 将云端 COMBINATION 属性写入定时器槽位。
 * @note 解析组合值、更新槽位，并将请求中的组合值原样回报；缺失或非法字段可能与保存状态不同。
 * @param[in]  piid   要写入的定时器 piid
 * @param[in]  val    请求中的组合值，函数不接管所有权
 * @param[out] result 类型不匹配时标记为失败的结果
 */
void iot_timer_prop_write(uint32_t piid, const xiot_prop_val_t *val, xiot_prop_result_t *result);

/**
 * @brief 向云端通知全部定时器槽位。
 * @param[in] client xcp_client 句柄
 */
void iot_timer_notify(void *client);

/**
 * @brief 释放本模块生成的 COMBINATION 值。
 * @note 传入 NULL 或非组合值时可安全返回。
 * @param[in,out] val 持有待释放组合内存的值
 */
void iot_timer_combination_release(xiot_prop_val_t *val);

#ifdef __cplusplus
}
#endif
