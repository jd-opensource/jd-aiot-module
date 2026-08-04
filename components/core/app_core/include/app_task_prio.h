/*
 * app_task_prio.h — the single source of truth for task scheduling.
 *
 * Every task's priority, core affinity and stack size is named here so the
 * whole system's scheduling is visible in one place (the old tree scattered
 * these as magic numbers across 15 xTaskCreate* sites).
 *
 * PRIORITY MAP (higher number = higher priority; FreeRTOS SMP, 2 cores)
 *
 *   9  CIAS_TX / AI_SEND   UART egress + WS uplink: must not be starved
 *   8  CIAS_RX             US673 frame ingress
 *   5  WS_CLIENT / BOOK_PING
 *   4  BOOK                deliberately BELOW WS_CLIENT so audiobook download
 *                          never starves the WS ping/pong keepalive
 *   3  TIMER_SCHED         device-timer worker (scans for due alarms, fires)
 *   1  EVENT_PUMP          runs on the main control task (app_main)
 *
 * LOAD-BEARING INVARIANT: BOOK(4) < WS_CLIENT(5) == BOOK_PING(5). The book
 * downloader must sit below the WS client, or heavy CDN pulls starve keepalive
 * and the connection drops. Do not reorder without re-reading the rationale.
 *
 * CORE AFFINITY: CIAS RX/TX are pinned to core 1 to keep US673 UART timing off
 * the Wi-Fi/main core. Everything else is unpinned (SMP-scheduled).
 */

#pragma once

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Priorities */
#define APP_TASK_PRIO_MONITOR      (1)   /* resource monitor: lowest, must barely perturb the load it samples */
#define APP_TASK_PRIO_EVENT_PUMP   (1)
#define APP_TASK_PRIO_AT_RX        (2)
#define APP_TASK_PRIO_AT_TX        (2)
#define APP_TASK_PRIO_TIMER_SCHED  (3)
#define APP_TASK_PRIO_CHAT_TIMER   (3)   /* ai_chat_timer worker (same tier as timer scheduler) */
#define APP_TASK_PRIO_BOOK         (4)
#define APP_TASK_PRIO_US673_OTA    (4)
#define APP_TASK_PRIO_OTA          (4)   /* one-shot ESP32 OTA download worker (same tier as the US673 OTA push) */
#define APP_TASK_PRIO_WS_CLIENT    (5)
#define APP_TASK_PRIO_BOOK_PING    (5)
#define APP_TASK_PRIO_IOT_CONNECT  (5)
#define APP_TASK_PRIO_CIAS_PROMPT  (6)
#define APP_TASK_PRIO_CIAS_RX      (8)
#define APP_TASK_PRIO_CIAS_TX      (9)
#define APP_TASK_PRIO_AI_SEND      (9)

/* Core affinity */
#define APP_TASK_CORE_CIAS         (1)
#define APP_TASK_CORE_ANY          (tskNO_AFFINITY)

/* Stack sizes (bytes) */
#define APP_TASK_STACK_AT_RX       (8 * 1024)
#define APP_TASK_STACK_AT_USJ      (6 * 1024)   /* USB-JTAG cmd mirror: lighter than AT_RX, matches legacy usj_cmd_rx */
#define APP_TASK_STACK_AT_TX       (6 * 1024)
#define APP_TASK_STACK_CIAS_RX     (6 * 1024)
#define APP_TASK_STACK_CIAS_TX     (6 * 1024)   /* US673 UART egress; hwm showed only ~320B free at 4KB */
#define APP_TASK_STACK_CIAS_PROMPT (4 * 1024)
#define APP_TASK_STACK_BOOK        (12 * 1024)
#define APP_TASK_STACK_BOOK_PING   (6 * 1024)
#define APP_TASK_STACK_AI_SEND     (8 * 1024)
#define APP_TASK_STACK_WS_CLIENT   (6 * 1024)   /* esp_websocket_client internal task (ws_cfg.task_stack) */
#define APP_TASK_STACK_WS_CONNECT  (8 * 1024)   /* transient: ensure_botid TLS POSTs + WS connect */
#define APP_TASK_STACK_IOT_CONNECT (8 * 1024)   /* transient: ensure_cert TLS POST + xcp_client_new/start */
#define APP_TASK_STACK_US673_OTA   (6 * 1024)   /* US673 CIAS firmware push (reads us673_ota partition) */
#define APP_TASK_STACK_OTA         (4 * 1024)   /* one-shot OTA download worker (matches legacy ota thread) */
#define APP_TASK_STACK_TIMER_SCHED (8 * 1024)   /* device-timer worker: xcp_client_send on a fired alarm */
#define APP_TASK_STACK_CHAT_TIMER  (4 * 1024)   /* ai_chat_timer worker: silent-window / force-end dispatch */
#define APP_TASK_STACK_MONITOR     (3 * 1024)   /* resource monitor: uxTaskGetSystemState snapshot is heap-allocated, not on this stack */

#ifdef __cplusplus
}
#endif
