/*
 * svc_monitor.h — periodic system resource monitor.
 * Passive diagnostic service: logs per-core CPU load and SRAM/PSRAM heap at a
 * fixed cadence; subscribes to and publishes no events.
 */

#pragma once

#include "app_service.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Resource-monitor service descriptor (see app_service.h lifecycle).
 */
const app_service_t *svc_monitor_service(void);

#ifdef __cplusplus
}
#endif
