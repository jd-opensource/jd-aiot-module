/*
 * ai_latency_trace.c — AI 对话延迟打点，接口见 ai_latency_trace.h。
 * 纯日志诊断模块：无任务、无队列、无定时器，四个入口共约 100 行。
 */

#include "ai_latency_trace.h"

#include "esp_timer.h"
#include "joyinside_log.h"

/* 标识 AI 对话延迟打点输出的日志。 */
static const char *TAG = "ai_latency";

/* 本轮第一次上行成功的毫秒时刻；0 表示未臂上。仅 ai_send 任务写入。
   毫秒值在秒级 X 测量下分辨率充足，32 位对齐写天然原子（约 49 天回绕，诊断无碍）。 */
static volatile uint32_t s_w_start_ms;

/* 当前轮次编号，每收到一次 IS_FINAL 自增；跨任务读取，32 位对齐原子。 */
static volatile uint32_t s_round_id;

/* 最近一次 IS_FINAL 的毫秒时刻；0 表示当前轮没有待配对的 Y 起点。仅 WS 任务写入。 */
static uint32_t s_final_ms;

/* 当前轮是否已有二进制音频落账，防止一包分块或多包重复打 Y。仅 WS 任务访问。 */
static bool s_bin_logged;

/**
 * @brief 读取当前毫秒时刻。
 * @return esp_timer 微秒时长的毫秒换算值。
 */
static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/**
 * @brief 记录本轮第一次上行二进制帧发送成功的时刻（W 起点）。
 * @return 无返回值；后续成功帧不重复记录（自重臂：IS_FINAL 后失效）。
 */
void ai_latency_on_uplink_ok(void)
{
    /* 条件：本轮已有成功上行，不重复刷新 W 起点。 */
    if (s_w_start_ms != 0)
    {
        return;
    }
    s_w_start_ms = now_ms();
}

/**
 * @brief 记录收到云端 ASR IS_FINAL 的时刻（X/W 终点 / Y 起点）。
 * @param[in] speech_ms 本轮用户语音时长（毫秒）；缺失或非法（负值）时
 *            本轮 X 落 invalid，W/Y 不受影响。
 * @return 无返回值；若上一轮 Y 尚未落账，先打 abandoned 行再滚动轮次。
 */
void ai_latency_on_asr_final(int32_t speech_ms)
{
    uint32_t now = now_ms();

    /* 条件：上一轮 IS_FINAL 之后始终没有 TTS 首包到达；x_end 被本次覆盖前留痕。 */
    if (s_final_ms != 0)
    {
        joyinside_log_info(TAG, "[LAT] t%u Y=abandoned", (unsigned)s_round_id);
    }

    s_round_id++;
    s_final_ms = now;
    s_bin_logged = false;

    /* 快照后清零：W 与 X 的计算都使用本轮原始值。 */
    uint32_t w_start = s_w_start_ms;
    s_w_start_ms = 0;

    /* W：首帧上行 → IS_FINAL（含说话时长）。 */
    if (w_start != 0)
    {
        joyinside_log_info(TAG, "[LAT] t%u W=%lums",
                           (unsigned)s_round_id,
                           (unsigned long)(now - w_start));
    }
    else
    {
        joyinside_log_info(TAG, "[LAT] t%u W=noarm", (unsigned)s_round_id);
    }

    /* X：云端 VAD 判停 → IS_FINAL（剔除说话时长）。
       X = W − speech_ms（W 首帧上行紧贴用户开口，减去云端测得的语音时长即
       得"说完 → 定稿返回"）。合法性：有 W 起点、时长非负、不超过 W。 */
    if (w_start != 0 && speech_ms >= 0 && (uint32_t)speech_ms <= now - w_start)
    {
        joyinside_log_info(TAG, "[LAT] t%u X=%lums",
                           (unsigned)s_round_id,
                           (unsigned long)(now - w_start - (uint32_t)speech_ms));
    }
    else
    {
        joyinside_log_info(TAG, "[LAT] t%u X=invalid", (unsigned)s_round_id);
    }
}

/**
 * @brief 记录首包云端 TTS 二进制音频通过退出门后的到达时刻（Y 终点）。
 * @return 无返回值；同一轮次内后续二进制帧不重复记录。
 */
void ai_latency_on_tts_first_bin(void)
{
    /* 条件：当前轮没有待配对的 IS_FINAL 时刻（迟到音频、空回复轮）。 */
    if (s_final_ms == 0)
    {
        return;
    }
    /* 条件：本轮已有二进制音频落账。 */
    if (s_bin_logged)
    {
        return;
    }
    s_bin_logged = true;

    uint32_t now = now_ms();
    joyinside_log_info(TAG, "[LAT] t%u Y=%lums",
                       (unsigned)s_round_id,
                       (unsigned long)(now - s_final_ms));
    s_final_ms = 0; /* 消费后失效；同轮迟到音频不再产生 Y。 */
}

/**
 * @brief 开新轮次前清除过期的上行臂与未消费的 IS_FINAL 时刻。
 * @return 无返回值；打断与超时收尾路径调用，防止旧轮时刻错配到新轮。
 */
void ai_latency_round_reset(void)
{
    /* 打断或开新轮：在途语音段的 W 起点已不属于新轮，清零；
       未落账的 x_end 留给 abandoned 机制在下次 IS_FINAL 时检测。 */
    s_w_start_ms = 0;
}
