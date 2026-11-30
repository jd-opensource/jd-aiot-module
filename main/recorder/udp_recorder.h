/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef _UDP_RECORDER_H
#define _UDP_RECORDER_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 双路 UDP 录音旁路：原始 MIC + AFE 处理后。
 *
 * 设计目标：作为现有 AFE 链路上的一个可热开关 tap，业务照常运行，不重启、不另起 WiFi。
 *   - PC 工具通过 UDP 心跳（端口 3333）热开关录音并发现设备；
 *   - 录音数据经 UDP（端口 3334）流式发给 PC，PC 写两路 WAV。
 *
 * 关录音时，feed_* 仅读一个标志即返回，对实时音频任务近零开销。 */

/* app_main 调用一次：起心跳监听 + 发送任务（任务内部自行等待 WiFi 就绪）。 */
void udp_recorder_init(void);

/* tap 入口先查这个，极轻量。true 表示 PC 已请求录音且对端已知。 */
bool udp_recorder_is_recording(void);

/* 原始 MIC tap（feed_Task 调用）：TDM 交错 int16，samples_per_ch 个样本/通道，channels 通道。 */
void udp_recorder_feed_raw(const int16_t *buf, int samples_per_ch, int channels);

/* AFE 处理后 tap（w_detect_Task 调用）：单通道 int16，bytes 字节。 */
void udp_recorder_feed_afe(const int16_t *buf, int bytes);

/* 唤醒发生时调用：给下一包 AFE 数据打唤醒标记。 */
void udp_recorder_mark_wakeup(void);

#ifdef __cplusplus
}
#endif

#endif /* _UDP_RECORDER_H */
