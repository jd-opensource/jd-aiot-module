/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include "sdkconfig.h"
#include "lat_probe.h"

#if CONFIG_TD_ENABLE_DEBUG_LOG

#include "esp_timer.h"
#include "joyinside_log.h"

/* 本轮锚点。写方分布在 AFE 事件线程与 WS 回调线程，读方只在同一函数内，
 * 均为单字 uint32，volatile 足够，无需加锁。 */
static volatile uint32_t s_turn      = 0;
static volatile uint32_t s_t_wake    = 0;
static volatile uint32_t s_t_mic     = 0;
static volatile uint32_t s_t_vad_end = 0;
static volatile uint32_t s_t_final   = 0;
static volatile uint32_t s_t_bin0    = 0;

uint32_t lat_now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* 有符号差值，天然跨越 uint32 毫秒的 49.7 天回绕 */
static inline int32_t lat_diff(uint32_t t1, uint32_t t0)
{
    return (int32_t)(t1 - t0);
}

uint32_t lat_get_turn_id(void)
{
    return s_turn;
}

void lat_turn_begin(void)
{
    s_turn++;
    s_t_wake    = 0;
    s_t_mic     = 0;
    s_t_vad_end = 0;
    s_t_final   = 0;
    s_t_bin0    = 0;
}

void lat_mark_wakeup(void)
{
    /* 唤醒词检出时刻。调用点紧随 lat_turn_begin()，此时锚点刚清零。 */
    s_t_wake = lat_now_ms();
    joyinside_log_info("[LAT] t%u wakeup=%u", (unsigned)s_turn, (unsigned)s_t_wake);
}

void lat_mark_capture_open(void)
{
    if (s_t_mic != 0) {
        return;   /* 本轮只认第一次开麦 */
    }
    s_t_mic = lat_now_ms();

    if (s_t_wake != 0) {
        joyinside_log_info("[LAT] t%u W=%dms", (unsigned)s_turn,
                           (int)lat_diff(s_t_mic, s_t_wake));
    } else {
        /* 无唤醒锚点：持续对话重开麦、WS 重连后补开等。W 对这类轮次无定义。 */
        joyinside_log_debug("[LAT] t%u W=n/a (no wakeup anchor)", (unsigned)s_turn);
    }
}

void lat_mark_vad_end(void)
{
    /* 一轮内多次触发（用户中途停顿）时后一次覆盖前一次，
     * 自然取到最后一次闭嘴时刻——云端也是从最后一段静音开始判定。 */
    s_t_vad_end = lat_now_ms();
    joyinside_log_info("[LAT] t%u vad_end=%u", (unsigned)s_turn, (unsigned)s_t_vad_end);
}

void lat_mark_asr_final(uint32_t t_final_ms)
{
    if (s_t_final != 0) {
        return;   /* 本轮只认第一条 IS_FINAL */
    }
    s_t_final = t_final_ms;

    if (s_t_vad_end != 0) {
        joyinside_log_info("[LAT] t%u X=%dms", (unsigned)s_turn,
                           (int)lat_diff(s_t_final, s_t_vad_end));
    } else {
        /* 本轮没拿到闭嘴锚点：唤醒词轮次、全双工未触发 VAD_END 等。
         * 显式报出，不拿残留值做差。 */
        joyinside_log_warn("[LAT] t%u X=n/a (no vad_end anchor)", (unsigned)s_turn);
    }
}

void lat_mark_tts_bin(void)
{
    if (s_t_bin0 != 0) {
        return;   /* 本轮只认第一个 binary 帧 */
    }
    s_t_bin0 = lat_now_ms();

    if (s_t_final != 0) {
        joyinside_log_info("[LAT] t%u Y=%dms", (unsigned)s_turn,
                           (int)lat_diff(s_t_bin0, s_t_final));
    } else {
        joyinside_log_debug("[LAT] t%u Y=n/a (no is_final anchor)", (unsigned)s_turn);
    }
}

#else
/* 关闭态：避免空翻译单元（ISO C 要求至少一个声明） */
typedef int lat_probe_disabled_placeholder_t;
#endif /* CONFIG_TD_ENABLE_DEBUG_LOG */