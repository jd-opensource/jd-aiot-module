/*
 * AI 对话延迟打点。测量三段时延：
 *   W = 本轮第一次 Opus 上行成功 → 收到云端 ASR IS_FINAL（含用户说话时长）；
 *   X = 云端 VAD 判定说话结束 → IS_FINAL 到达（剔除说话时长）。本轮语音
 *       时长由 IS_FINAL 载荷 vadEndTime−vadStartTime 给出（云端音频流
 *       时间轴绝对秒值，差值消零点）；X = W − speech_ms，数值含约一个
 *       单向上行网络延迟加云端 VAD 尾静音窗的固定偏移；
 *   Y = IS_FINAL → 首包云端 TTS 二进制音频到达。
 * 所有事件仅输出 INFO 日志，不保存任何状态；分析全靠离线 grep [LAT] 行。
 *
 * 轮次隔离（多轮对话防错配）：
 *   - round_id 单调递增，W/X 与 Y 日志行都携带，每轮自增一次；
 *   - 自重臂：IS_FINAL 消费 W 起点后即失效，下一段语音自动重新臂上；
 *   - 新 IS_FINAL 覆盖未消费 x_end 时打 abandoned 行，标记上一轮回复未到达；
 *   - 开轮与打断路径调用 ai_latency_round_reset()，丢弃过期 arm。
 *
 * 执行上下文（状态所有权）：
 *   - on_uplink_ok：ai_send 任务；仅写 W 起点（首帧上行）。
 *   - on_asr_final / on_tts_first_bin：WS 任务；写 round_id 与 x_end。
 *   - round_reset：开轮事件任务或唤醒路径；清当前 arm。
 *   跨任务共享仅 32 位对齐的毫秒值与整数，天然原子，无需加锁。
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

  /**
   * @brief 记录本轮第一次上行二进制帧发送成功的时刻（W 起点）。
   * @return 无返回值；后续成功帧不重复记录（自重臂：IS_FINAL 后失效）。
   */
  void ai_latency_on_uplink_ok(void);

  /**
   * @brief 记录收到云端 ASR IS_FINAL 的时刻（X/W 终点 / Y 起点）。
   * @param[in] speech_ms 本轮用户语音时长（毫秒），来自 IS_FINAL 载荷
   *            vadEndTime 与 vadStartTime 的差值；缺失或非法时传负值，
   *            X 落 invalid。
   * @return 无返回值；若上一轮 Y 尚未落账，先打 abandoned 行再滚动轮次。
   */
  void ai_latency_on_asr_final(int32_t speech_ms);

  /**
   * @brief 记录首包云端 TTS 二进制音频通过退出门后的到达时刻（Y 终点）。
   * @return 无返回值；同一轮次内后续二进制帧不重复记录。
   */
  void ai_latency_on_tts_first_bin(void);

  /**
   * @brief 开新轮次前清除过期的上行臂与未消费的 IS_FINAL 时刻。
   * @return 无返回值；打断与超时收尾路径调用，防止旧轮时刻错配到新轮。
   */
  void ai_latency_round_reset(void);

#ifdef __cplusplus
}
#endif
