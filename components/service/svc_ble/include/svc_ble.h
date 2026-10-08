/*
 * svc_ble.h — BLE 配网服务。
 * 收到 APP_EVT_BLE_START 后启动 NimBLE 外设并广播 "JD.IoT.<mac>"，
 * 将收到的 Wi-Fi 凭据写入 Flash（NVS），再次检查配网状态以连接网络。
 * 配网广播运行期间重复的 APP_EVT_BLE_START 直接忽略，不会重播配网提示音。
 */

#pragma once

#include <stdbool.h>

#include "app_service.h"

#ifdef __cplusplus
extern "C"
{
#endif

/**
 * @brief 获取用于注册的 BLE 配网服务生命周期描述符。
 *
 * @return BLE 配网服务生命周期描述符。
 */
const app_service_t *svc_ble_service(void);

/**
 * @brief 查询 BLE 配网广播是否正在运行。
 *
 * @return 正在配网返回 true，否则返回 false。
 * @note 从 APP_EVT_BLE_START 到 APP_EVT_BLE_STOP（成功、超时或显式停止）期间返回 true。
 *       共用 NimBLE 主机的模块（如近场唤醒 BLE 仲裁）不得在配网持有主机时占用广播或扫描通道。
 */
bool svc_ble_is_provisioning(void);

#ifdef __cplusplus
}
#endif
