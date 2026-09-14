/*
 * app_task_prio.h — 任务调度参数的唯一来源，优先级、核心亲和性和栈大小
 * 在此命名，避免散落字面量。
 *
 * 优先级表（数值越大优先级越高；SMP 双核）
 *   9  CIAS_TX / AI_SEND   UART 发送 + WS 上行：不得饥饿
 *   8  CIAS_RX             US673 帧接收
 *   5  WS_CLIENT / BOOK_PING
 *   4  BOOK                低于 WS_CLIENT，避免有声书下载阻塞保活
 *   3  TIMER_SCHED         设备定时器工作任务
 *   1  EVENT_PUMP          主控制任务（app_main）
 *
 * 关键不变量：BOOK(4) < WS_CLIENT(5) == BOOK_PING(5)，
 * 未重新核对设计依据前不得调整顺序。
 *
 * 核心亲和性：CIAS RX/TX 固定到核心 1，使 US673 UART 时序避开
 * Wi-Fi 和主核心；其余任务不固定核心。
 */

#pragma once

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 优先级 */
#define APP_TASK_PRIO_MONITOR      (1)   /* 资源监控：最低优先级，尽量不扰动被采样负载 */
#define APP_TASK_PRIO_EVENT_PUMP   (1)
#define APP_TASK_PRIO_AT_RX        (2)
#define APP_TASK_PRIO_AT_TX        (2)
#define APP_TASK_PRIO_TIMER_SCHED  (3)
#define APP_TASK_PRIO_CHAT_TIMER   (3)   /* ai_chat_timer 工作任务，与定时器调度器同级 */
#define APP_TASK_PRIO_BOOK         (4)
#define APP_TASK_PRIO_RECORD_CTRL  (4)   /* 声学测试控制面：串行推进模式和失败恢复 */
#define APP_TASK_PRIO_RECORD_WS    (4)   /* 声学测试 WS 服务：收发控制帧与 PCM，不压过 CIAS */
#define APP_TASK_PRIO_RECORD_DL    (4)   /* WAV HTTP 下载：持续喂播放环，低于网络协议任务 */
#define APP_TASK_PRIO_US673_OTA    (4)
#define APP_TASK_PRIO_OTA          (4)   /* 单次 ESP32 OTA 下载任务，与 US673 OTA 推送同级 */
#define APP_TASK_PRIO_WS_CLIENT    (5)
#define APP_TASK_PRIO_BOOK_PING    (5)
#define APP_TASK_PRIO_IOT_CONNECT  (5)
#define APP_TASK_PRIO_CIAS_PROMPT  (6)
#define APP_TASK_PRIO_CIAS_RX      (8)
#define APP_TASK_PRIO_CIAS_TX      (9)
#define APP_TASK_PRIO_AI_SEND      (9)

/* 核心亲和性 */
#define APP_TASK_CORE_CIAS         (1)
#define APP_TASK_CORE_ANY          (tskNO_AFFINITY)

/* 栈大小（字节） */
#define APP_TASK_STACK_AT_RX       (8 * 1024)
#define APP_TASK_STACK_AT_USJ      (6 * 1024)   /* USB-JTAG 命令镜像：轻于 AT_RX，与旧版 usj_cmd_rx 一致 */
#define APP_TASK_STACK_AT_TX       (6 * 1024)
#define APP_TASK_STACK_CIAS_RX     (6 * 1024)
#define APP_TASK_STACK_CIAS_TX     (6 * 1024)   /* US673 UART 发送；4KB 时 HWM 显示仅余约 320B */
#define APP_TASK_STACK_CIAS_PROMPT (5 * 1024)   /* play_engine；4KB 时 HWM 显示仅余约 380B，增加 1K */
#define APP_TASK_STACK_BOOK        (12 * 1024)
#define APP_TASK_STACK_RECORD_CTRL (6 * 1024)   /* JSON控制、状态广播及恢复调用 */
#define APP_TASK_STACK_RECORD_WS   (5 * 1024)   /* HTTPD WebSocket 会话处理 */
#define APP_TASK_STACK_RECORD_DL   (8 * 1024)   /* HTTP/WAV解析与分块下发，局部缓冲较大 */
#define APP_TASK_STACK_BOOK_PING   (6 * 1024)
#define APP_TASK_STACK_AI_SEND     (8 * 1024)
#define APP_TASK_STACK_WS_CLIENT   (6 * 1024)   /* esp_websocket_client 内部任务（ws_cfg.task_stack） */
#define APP_TASK_STACK_WS_CONNECT  (8 * 1024)   /* 临时任务：ensure_botid TLS POST + WS 连接 */
#define APP_TASK_STACK_IOT_CONNECT (8 * 1024)   /* 临时任务：ensure_cert TLS POST + xcp_client_new/start */
#define APP_TASK_STACK_US673_OTA   (6 * 1024)   /* US673 CIAS 固件推送，读取 us673_ota 分区 */
#define APP_TASK_STACK_OTA         (4 * 1024)   /* 单次 OTA 下载任务，与旧版 ota 线程一致 */
#define APP_TASK_STACK_TIMER_SCHED (8 * 1024)   /* 设备定时器任务：闹钟触发时调用 xcp_client_send */
#define APP_TASK_STACK_CHAT_TIMER  (5 * 1024)   /* 超时清理时，4KB 栈 HWM 最低余量为 348B */
#define APP_TASK_STACK_MONITOR     (4 * 1024)   /* 资源监控：3K 栈 HWM 最低约余 380B，增加 1K */

#ifdef __cplusplus
}
#endif
