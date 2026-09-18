/*
 * 近场唤醒仲裁服务。
 *
 * 将 US673 唤醒事件送入兼容 v1.6.0 的近场仲裁流程（UDP 组播与 BLE
 * 广播/扫描）。胜出设备重新投递 APP_EVT_NEAR_WAKE_WIN，失败设备保持静默。
 * 语音唤醒与近场仲裁开关仅在编译启用近场唤醒服务时支持运行时持久化配置。
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "app_service.h"

#ifdef __cplusplus
extern "C"
{
#endif

/**
 * @brief 获取用于注册的近场唤醒服务生命周期描述符。
 * @return 近场唤醒服务描述符指针。
 */
const app_service_t *svc_near_wake_service(void);

/**
 * @brief 设置并持久化语音唤醒业务开关。
 * @param enabled true表示处理硬件唤醒，false表示确认后保持静默。
 * @return ESP_OK表示成功；编译未启用时开启请求返回ESP_ERR_NOT_SUPPORTED；其他值表示持久化失败。
 */
esp_err_t svc_near_wake_set_voice_enabled(bool enabled);

/**
 * @brief 查询语音唤醒业务开关。
 * @return 编译未启用时固定返回false；否则返回当前语音唤醒开关。
 */
bool svc_near_wake_is_voice_enabled(void);

/**
 * @brief 设置并持久化近场唤醒仲裁开关。
 * @param enabled true表示启用近场仲裁，false表示直接响应唤醒。
 * @return ESP_OK表示成功；编译未启用时开启请求返回ESP_ERR_NOT_SUPPORTED；其他值表示持久化失败。
 */
esp_err_t svc_near_wake_set_nearby_enabled(bool enabled);

/**
 * @brief 查询近场唤醒仲裁开关。
 * @return 编译未启用时固定返回false；否则返回当前近场仲裁开关。
 */
bool svc_near_wake_is_nearby_enabled(void);

/**
 * @brief 校验并持久化 RMS 拟合参数。
 * @param type 拟合类型，当前仅支持线性拟合。
 * @param param1 线性拟合斜率。
 * @param param2 放大 100 倍保存的线性拟合截距。
 * @param param3 预留拟合参数。
 * @return ESP_OK 表示保存成功；ESP_ERR_NOT_SUPPORTED 表示类型不支持；ESP_FAIL 表示保存失败。
 */
esp_err_t svc_near_wake_set_rms_params(uint8_t type, int32_t param1,
                                       int32_t param2, int32_t param3);

#ifdef __cplusplus
}
#endif
