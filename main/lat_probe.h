/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef __LAT_PROBE_H__
#define __LAT_PROBE_H__

#include <stdint.h>
#include "sdkconfig.h"

/* ============================ latency probe ============================
 * 端到端时延探针，全程本地单一时钟（esp_timer），不依赖云端任何字段、
 * 不做跨机时钟比较。
 *
 *  唤醒词检出   开麦        用户闭嘴         IS_FINAL        首个 TTS binary
 *      │         │             │                │                  │
 *      ├─── W ───┤             ├─────── X ──────┼──────── Y ───────┤
 *      │         │             │                │                  │
 *  WAKEUP_START  │        AFE VAD_END     d_asr_func 入口    WS BINARY 回调
 *                │
 *        chat_capture_set(true)
 *
 *   W = 唤醒后开麦门控延迟（邻近唤醒仲裁窗 + 帧对齐）
 *   X = 云端静音判定 + ASR 出终结果
 *   Y = LLM 首 token + TTS 合成首包 + 下行
 *   E2E = X + Y（脚本侧由同轮 X、Y 相加得到）
 *
 * W 仅在「唤醒词冷启动轮」有定义：连续对话轮由 VAD_START 开轮，
 * 麦本就处于开启态，不存在 false→true 边沿，该轮 W 缺失（n/a）。
 *
 * 注意：X 的起点比用户真实闭嘴晚 vad_min_noise_ms（当前约 300ms），
 * 这是 AFE VAD 的固有语义，报数时必须同时声明该配置值，否则数据不可比。
 *
 * 由业务阻塞（UART 同步写、printf、rb_write 死等）造成的时延一律保留在
 * X / Y 内——那是用户真实等待的组成部分，不予剔除。
 * ===================================================================== */

#if CONFIG_TD_ENABLE_DEBUG_LOG

/** @brief 取当前单调时刻（ms） */
uint32_t lat_now_ms(void);

/** @brief 开启新一轮测量，清空本轮所有锚点 */
void lat_turn_begin(void);

/**
 * @brief 取当前轮次号（供 SEND_SLOW 等旁路打点归轮）
 *
 * 返回 0 表示尚未开轮（lat_turn_begin() 未被调用），
 * 此时打点方不应输出轮次号，脚本侧按"不可归轮"降级处理。
 */
uint32_t lat_get_turn_id(void);

/** @brief W 的起点：AFE 检出唤醒词（须在 lat_turn_begin() 之后调用） */
void lat_mark_wakeup(void);

/**
 * @brief W 的终点：上行采集门控由关转开（chat_capture false→true 边沿）
 *
 * 由 chat_capture_set() 内部调用，一处覆盖全部开麦路径
 * （邻近唤醒仲裁回调 / WiFi 未连直开 / 唤醒主路径 / 持续对话重开麦）。
 */
void lat_mark_capture_open(void);

/** @brief X 的起点：AFE 判定用户闭嘴 */
void lat_mark_vad_end(void);

/**
 * @brief X 的终点 / Y 的起点：收到本轮首条 ASR IS_FINAL
 * @param t_final_ms 调用方在 JSON 解析完成处取得的时刻，须为局部量
 */
void lat_mark_asr_final(uint32_t t_final_ms);

/** @brief Y 的终点：本轮首个 TTS 二进制帧到达 */
void lat_mark_tts_bin(void);

#else

#define lat_now_ms()                (0U)
#define lat_turn_begin()            do {} while (0)
#define lat_get_turn_id()           (0U)
#define lat_mark_wakeup()           do {} while (0)
#define lat_mark_capture_open()     do {} while (0)
#define lat_mark_vad_end()          do {} while (0)
#define lat_mark_asr_final(t)       do { (void)(t); } while (0)
#define lat_mark_tts_bin()          do {} while (0)

#endif /* CONFIG_TD_ENABLE_DEBUG_LOG */

#endif /* __LAT_PROBE_H__ */