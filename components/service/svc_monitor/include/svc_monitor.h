/*
 * svc_monitor.h — 周期性系统资源监控服务。
 * 该被动诊断服务按固定周期记录各核心 CPU 负载及 SRAM/PSRAM 堆状态，
 * 不订阅或发布事件。
 */

#pragma once

#include "app_service.h"

#ifdef __cplusplus
extern "C"
{
#endif

/**
 * @brief 获取资源监控服务描述符，描述符定义见 app_service.h。
 *
 * @return 资源监控服务描述符。
 */
const app_service_t *svc_monitor_service(void);

#ifdef __cplusplus
}
#endif
