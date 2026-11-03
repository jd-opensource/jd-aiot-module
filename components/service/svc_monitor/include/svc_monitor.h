/* 周期性系统资源监控：记录 CPU 负载和堆使用。 */

#pragma once

#include "app_service.h"

#ifdef __cplusplus
extern "C"
{
#endif

const app_service_t *svc_monitor_service(void);

#ifdef __cplusplus
}
#endif
