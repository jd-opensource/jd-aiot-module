/*
 * app_task_prio.h — 任务调度参数的唯一来源，优先级、核心亲和性和栈大小
 * 在此命名，避免散落字面量。
 *
 * 优先级表（数值越大优先级越高；SMP 双核）
 *   9  CIAS_TX / AI_SEND   UART 发送 + WS 上行：不得饥饿
 *   8  CIAS_RX             US673 帧接收
 *   5  WS_CLIENT / BOOK_PING / RECORD_WS
 *   4  BOOK                低于 WS_CLIENT，避免有声书下载阻塞保活
 *   3  TIMER_SCHED         设备定时器工作任务
 *   1  EVENT_PUMP          主控制任务（app_main）
 *
 * 关键不变量：BOOK(4) < WS_CLIENT(5) == BOOK_PING(5) == RECORD_WS(5)。
 * RECORD_WS 只服务声学测试，录音与有声书不会并行，因此与保活同级。
 * 未重新核对设计依据前不得调整顺序。
 *
 * 核心亲和性：CIAS RX/TX 固定到核心 1，使 US673 UART 时序避开
 * Wi-Fi 和主核心；其余任务不固定核心。
 */

#pragma once

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* 优先级 */
#define APP_TASK_PRIO_MONITOR      (1)              /* 资源监控任务优先级 */
#define APP_TASK_PRIO_EVENT_PUMP   (1)              /* 主事件派发任务优先级 */
#define APP_TASK_PRIO_AT_RX        (2)              /* AT 接收任务优先级 */
#define APP_TASK_PRIO_AT_TX        (2)              /* AT 发送任务优先级 */
#define APP_TASK_PRIO_TIMER_SCHED  (3)              /* 设备定时器调度任务优先级 */
#define APP_TASK_PRIO_CHAT_TIMER   (3)              /* 对话定时器工作任务优先级 */
#define APP_TASK_PRIO_BOOK         (4)              /* 有声书下载任务优先级 */
#define APP_TASK_PRIO_RECORD_CTRL  (4)              /* 声学测试控制任务优先级 */
/* 声学测试 WebSocket 任务优先级；录音是测试功能，不与有声书并行。 */
#define APP_TASK_PRIO_RECORD_WS    (5)
#define APP_TASK_PRIO_RECORD_DL    (4)              /* WAV 下载任务优先级 */
#define APP_TASK_PRIO_US673_OTA    (4)              /* US673 OTA 推送任务优先级 */
#define APP_TASK_PRIO_OTA          (4)              /* ESP32 OTA 下载任务优先级 */
#define APP_TASK_PRIO_WS_CLIENT    (5)              /* WebSocket 客户端任务优先级 */
#define APP_TASK_PRIO_BOOK_PING    (5)              /* 有声书保活任务优先级 */
#define APP_TASK_PRIO_IOT_CONNECT  (5)              /* IoT 连接任务优先级 */
#define APP_TASK_PRIO_CIAS_PROMPT  (6)              /* CIAS 提示音任务优先级 */
#define APP_TASK_PRIO_CIAS_RX      (8)              /* CIAS 接收任务优先级 */
#define APP_TASK_PRIO_CIAS_TX      (9)              /* CIAS 发送任务优先级 */
#define APP_TASK_PRIO_AI_SEND      (9)              /* AI 音频上行任务优先级 */

/* 核心亲和性 */
#define APP_TASK_CORE_CIAS         (1)              /* CIAS 收发任务固定核心 */
#define APP_TASK_CORE_ANY          (tskNO_AFFINITY) /* 不固定核心的任务亲和性 */

/* 栈大小（字节） */
#define APP_TASK_STACK_AT_RX       (8 * 1024)       /* AT 接收任务栈大小 */
#define APP_TASK_STACK_AT_USJ      (6 * 1024)       /* USB-JTAG 命令镜像任务栈大小 */
#define APP_TASK_STACK_AT_TX       (6 * 1024)       /* AT 发送任务栈大小 */
#define APP_TASK_STACK_CIAS_RX     (6 * 1024)       /* CIAS 接收任务栈大小 */
#define APP_TASK_STACK_CIAS_TX     (6 * 1024)       /* CIAS 发送任务栈大小；4KB 时余量约 320B */
#define APP_TASK_STACK_CIAS_PROMPT (5 * 1024)       /* 提示音任务栈大小；4KB 时余量约 380B */
#define APP_TASK_STACK_BOOK        (12 * 1024)      /* 有声书下载任务栈大小 */
#define APP_TASK_STACK_RECORD_CTRL (6 * 1024)       /* 声学测试控制任务栈大小 */
#define APP_TASK_STACK_RECORD_WS   (5 * 1024)       /* 声学测试 WebSocket 任务栈大小 */
#define APP_TASK_STACK_RECORD_DL   (8 * 1024)       /* WAV 下载任务栈大小 */
#define APP_TASK_STACK_BOOK_PING   (6 * 1024)       /* 有声书保活任务栈大小 */
#define APP_TASK_STACK_AI_SEND     (8 * 1024)       /* AI 音频上行任务栈大小 */
#define APP_TASK_STACK_WS_CLIENT   (6 * 1024)       /* WebSocket 客户端内部任务栈大小 */
#define APP_TASK_STACK_WS_CONNECT  (8 * 1024)       /* Bot ID 获取与云连接临时任务栈大小 */
#define APP_TASK_STACK_IOT_CONNECT (8 * 1024)       /* 证书获取与 IoT 连接临时任务栈大小 */
#define APP_TASK_STACK_US673_OTA   (6 * 1024)       /* US673 OTA 推送任务栈大小 */
#define APP_TASK_STACK_OTA         (4 * 1024)       /* ESP32 OTA 下载任务栈大小 */
#define APP_TASK_STACK_TIMER_SCHED (8 * 1024)       /* 设备定时器任务栈大小 */
#define APP_TASK_STACK_CHAT_TIMER  (5 * 1024)       /* 对话定时器任务栈大小；4KB 时余量 348B */
#define APP_TASK_STACK_MONITOR     (4 * 1024)       /* 资源监控任务栈大小；3KB 时余量约 380B */

#ifdef __cplusplus
}
#endif
