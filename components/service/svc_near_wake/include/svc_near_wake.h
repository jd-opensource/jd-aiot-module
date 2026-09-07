/*
 * 近场唤醒仲裁服务。
 *
 * 将 US673 唤醒事件送入兼容 v1.6.0 的近场仲裁流程（UDP 组播与 BLE
 * 广播/扫描）。胜出设备重新投递 APP_EVT_NEAR_WAKE_WIN，失败设备保持静默。
 * 由 Kconfig 的 NEAR_WAKE_ENABLE_DEFAULT 编译期开关控制，无运行时开关。
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "app_service.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 获取用于注册的服务生命周期描述符。 */
const app_service_t *svc_near_wake_service(void);

/** 校验并持久化 RMS 拟合参数。 */
esp_err_t svc_near_wake_set_rms_params(uint8_t type, int32_t param1,
                                       int32_t param2, int32_t param3);

#ifdef __cplusplus
}
#endif
