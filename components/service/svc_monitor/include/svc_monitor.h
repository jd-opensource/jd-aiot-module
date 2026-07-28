/*
 * svc_monitor.h — periodic system resource monitor.
 *
 * A passive, diagnostic-only service. Once started it logs, at a fixed
 * cadence, per-core CPU load (core0/core1) and the internal-SRAM / PSRAM heap
 * figures. It subscribes to no events, publishes no events and mutates no
 * business state — safe to register or drop without affecting behaviour.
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
