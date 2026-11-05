/* ========================== ai_dialogue 框架卡 ==========================
 * 职责：AT 模组与云端对话之间的桥接：轮次开关、字幕转发、结束会话。
 *
 *   来源（入口 3）                    关键链路（本模块）                    去向（出口 4）
 * ① AT 命令帧 ─► ai_dialogue_on_at_frame ─┬─► handle_xxx（6 个命令） ─────► AT 回应帧
 *                                        └─[0x040A]─► 结束会话 + 退出提示音 ─► 放音
 * ② 会话层 ───► forward_tts / forward_asr ─► subtitle_send ──────────────► AT 字幕帧
 * ③ 会话层 ───► ai_dialogue_end_session ─► 有声书/音频/会话/计时复位 ───► APP 云端打断 + 模组对话结束
 *
 * [前置条件] 字幕转发已打开（ai_dialogue_set_tts_forward 或 Flash 中的开关为开）
 * 时序：AT 命令 → 分派处理 → 发回应帧；结束会话 → 复位各子系统 → 通知模组对话结束
 * 文件职责：ai_dialogue.c AT 命令分派、字幕转发、对话状态通知
 * ====================================================================== */

#include "ai_dialogue.h"

#include <string.h>

#include "joyinside_log.h"

#include "app_mem.h"
#include "drv_at_uart.h"
#include "drv_us673.h"
#include "ai_outbound.h"
#include "ai_session.h"
#include "ai_book.h"
#include "ai_chat_timer.h"
#include "svc_audio.h"
#include "svc_dev_info.h"
#include "at_cmd_ids.h"

/* 对话桥接模块写入日志时使用的标签。 */
static const char *TAG = "ai_dialogue";

/* WRITE_DIALOGUE_STATUS 载荷值：0 表示对话结束。 */
#define AT_CHAT_OVER      0
/* WRITE_DIALOGUE_STATUS 载荷值：1 表示对话开始。 */
#define AT_CHAT_START     1

/* 单帧字幕的最大字节数，避免超过 AT 层载荷上限。 */
#define AT_SUBTITLE_CHUNK AT_UART_PAYLOAD_MAX

/* 标记当前对话轮次是否开启，供会话控制与状态查询跨任务读取。 */
static volatile bool s_in_chat;
/* 标记是否允许向模组转发 TTS 与 ASR 字幕。 */
static volatile bool s_tts_forward;

/**
 * @brief 更新对话轮次状态，并在状态发生变化时通知模组。
 * @param[in] active true 表示开启轮次，false 表示结束轮次。
 * @return 无返回值。
 */
void ai_dialogue_set_active(bool active)
{
    /* 当前状态已经等于目标状态时无需重复发送状态通知。 */
    if (s_in_chat == active)
    {
        return; /* 保持既有状态，不重复上报 WRITE_DIALOGUE_STATUS。 */
    }

    s_in_chat = active;
    /* 保存本次发送给模组的对话状态载荷值。 */
    uint8_t status = active ? AT_CHAT_START : AT_CHAT_OVER;
    drv_at_uart_raw_send(AT_CMD_WRITE_DIALOGUE_STATUS, &status, 1);
}

/**
 * @brief 查询当前对话轮次是否开启。
 * @return 轮次已开启时返回 true，否则返回 false。
 */
bool ai_dialogue_is_active(void)
{
    return s_in_chat;
}

/**
 * @brief 结束当前对话轮次并复位音频、会话和计时状态。
 * @param[in] send_interrupt true 表示向云端发送打断消息，false 表示跳过发送。
 * @return 无返回值。
 *
 * @note 这里只让云端退出本轮；能不能发上行音频是连接级状态，留给下一次对话复用。
 */
void ai_dialogue_end_session(bool send_interrupt)
{
    ai_book_abort();
    drv_us673_set_chat_active(false);
    drv_us673_mic_stop();
    /* 连接没有断开，上行可用状态留给下一次唤醒开始新对话时复用。 */
    ai_session_set_chat_exited(true);

    /* 调用方要求通知云端时发送 CLIENT_INTERRUPT。 */
    if (send_interrupt)
    {
        ai_outbound_send_interrupt();
    }

    ai_dialogue_set_active(false);
    drv_us673_encode_reset();
    drv_us673_play_reset();
    ai_chat_timer_stop();
}

/**
 * @brief 更新字幕转发开关，并将兼容格式的开关值写入 Flash。
 * @param[in] enable true 表示允许转发字幕，false 表示禁止转发。
 * @return 无返回值。
 */
void ai_dialogue_set_tts_forward(bool enable)
{
    s_tts_forward = enable;
    /* 保存准备写入 Flash 的一字节字幕开关值。 */
    uint8_t v = enable ? 1 : 0;
    dev_info_set(KV_AUDIO_TTS_ENABLE, &v, sizeof(v));
}

/**
 * @brief 从 Flash 读取字幕转发开关。
 * @return 无返回值；设置不存在或读取失败时保持默认关闭状态。
 */
void ai_dialogue_init(void)
{
    /* 接收从 Flash 读取的一字节字幕开关值。 */
    uint8_t v = 0;

    /* 成功读到开关值时才用其真假语义更新字幕转发开关。 */
    if (dev_info_get(KV_AUDIO_TTS_ENABLE, (char *)&v, sizeof(v)) == ESP_OK)
    {
        s_tts_forward = v ? true : false;
    }
}

/* 校验字幕转发条件，并按 AT 单帧载荷上限分块发送文本。 */
static void subtitle_send(uint16_t cmd, const char *text, int len)
{
    /* 不允许转发、文本地址为空或文本长度非正时均不能发送字幕。 */
    if (!s_tts_forward || !text || len <= 0)
    {
        return;
    }

    /* off 记录当前字幕分块相对文本起始地址的字节偏移。 */
    for (int off = 0; off < len; off += AT_SUBTITLE_CHUNK)
    {
        /* chunk 保存当前分块尚可发送的字节数。 */
        int chunk = len - off;

        /* 剩余文本超过单帧上限时仅发送一个最大载荷分块。 */
        if (chunk > AT_SUBTITLE_CHUNK)
        {
            chunk = AT_SUBTITLE_CHUNK;
        }

        drv_at_uart_raw_send(cmd, (const uint8_t *)(text + off), (uint16_t)chunk);
    }
}

/**
 * @brief 将 TTS 文本按字幕帧转发给模组。
 * @param[in] text 待转发的 TTS 文本起始地址。
 * @param[in] len 待转发文本的字节数。
 * @return 无返回值。
 */
void ai_dialogue_forward_tts(const char *text, int len)
{
    subtitle_send(AT_CMD_TTS_SENTENCE, text, len);
}

/**
 * @brief 将 ASR 文本按字幕帧转发给模组。
 * @param[in] text 待转发的 ASR 文本起始地址。
 * @param[in] len 待转发文本的字节数。
 * @return 无返回值。
 */
void ai_dialogue_forward_asr(const char *text, int len)
{
    subtitle_send(AT_CMD_ASR_TEXT, text, len);
}

/* 回复模组查询的当前对话轮次状态。 */
static void handle_dialogue_status_req(void)
{
    /* 保存返回给模组的当前对话轮次状态值。 */
    uint8_t s = s_in_chat ? 1 : 0;
    drv_at_uart_raw_send(AT_CMD_DIALOGUE_STATUS_RSP, &s, 1);
}

/* 打断云端当前回复，并回复模组打断响应。 */
static void handle_audio_interrupt_req(void)
{
    ai_outbound_send_interrupt();
    drv_at_uart_raw_send(AT_CMD_AUDIO_INTERUPTION_RSP, NULL, 0);
}

/* 应答模组的麦克风使能请求，并在状态变化时更新音频总开关。 */
static void handle_mic_enable(const uint8_t *payload, uint16_t len)
{
    drv_at_uart_raw_send(AT_CMD_MIC_ENABLE_RSP, NULL, 0);

    /* 载荷地址为空或不足一个字节时无法读取麦克风使能值。 */
    if (!payload || len < 1)
    {
        joyinside_log_warn(TAG, "MIC_ENABLE: empty payload");
        return;
    }

    /* 保存命令首字节转换得到的音频总开关目标状态。 */
    bool enable = payload[0] ? true : false;

    /* 目标状态与音频总开关相同时无需重复应用。 */
    if (enable == svc_audio_is_enabled())
    {
        return;
    }

    /* 音频服务统一应用麦克风与扬声器有效状态，失败时仅记录而不伪造成功状态。 */
    esp_err_t err = svc_audio_set_enabled(enable);
    if (err != ESP_OK)
    {
        joyinside_log_warn(TAG, "MIC_ENABLE: apply failed: %s", esp_err_to_name(err));
        return;
    }
    joyinside_log_info(TAG, "MIC_ENABLE: audio_enable=%d", (int)enable);
}

/* 按主机要求立即退出对话：停掉本轮播报，播退出提示音，并回复模组停止响应。 */
static void handle_audio_stop_req(void)
{
    /* 主机 0x040A 要求退出：本轮仍开启时结束会话并播"对话已退出"提示音。 */
    if (s_in_chat)
    {
        /* 结束会话里的 play_reset 会立刻打断正在播的云端回复。 */
        ai_dialogue_end_session(true);
        drv_us673_play_prompt("voice_exit.mp3");
    }

    /* 本轮已结束时只回停止响应，不重复播提示音。 */
    drv_at_uart_raw_send(AT_CMD_AUDIO_STOP_RSP, NULL, 0);
}

/* 按模组要求更新字幕转发开关，并回复模组使能响应。 */
static void handle_tts_enable_req(const uint8_t *payload, uint16_t len)
{
    /* 载荷地址有效且至少包含一个字节时才更新字幕转发开关。 */
    if (payload && len >= 1)
    {
        ai_dialogue_set_tts_forward(payload[0] ? true : false);
        joyinside_log_info(TAG, "TTS_ENABLE: subtitle forward=%d", (int)(payload[0] ? 1 : 0));
    }
    drv_at_uart_raw_send(AT_CMD_TTS_ENABLE_RSP, NULL, 0);
}

/* 校验文本转语音请求，打断当前回复后请求云端播报，并回复执行状态。 */
static void handle_text_to_speech(const uint8_t *payload, uint16_t len)
{
    /* 保存返回给模组的处理状态，0 表示成功，1 表示失败。 */
    uint8_t status = 0;

    /* 文本地址为空或文本长度为零时请求参数无效。 */
    if (!payload || len == 0)
    {
        status = 1;
        drv_at_uart_raw_send(AT_CMD_TEXT2SPEECH_RSP, &status, 1);
        return;
    }

    ai_outbound_send_interrupt();
    drv_us673_play_reset();

    /* 指向为云端播报请求分配的以空字符结尾的临时文本。 */
    char *str = (char *)app_mem_alloc_psram((size_t)len + 1);

    /* 临时文本分配失败时无法向云端提交播报请求。 */
    if (!str)
    {
        joyinside_log_err(TAG, "TEXT2SPEECH: OOM (%u B)", (unsigned)len + 1);
        status = 1;
        drv_at_uart_raw_send(AT_CMD_TEXT2SPEECH_RSP, &status, 1);
        return;
    }

    memcpy(str, payload, len);
    str[len] = '\0';

    /* 云端文本转语音请求返回非成功码时向模组报告执行失败。 */
    if (ai_outbound_text_to_speech(str) != ESP_OK)
    {
        status = 1;
    }

    app_mem_free(str);
    drv_at_uart_raw_send(AT_CMD_TEXT2SPEECH_RSP, &status, 1);
}

/**
 * @brief 在 AT RX 任务中按命令字分派入站对话控制帧并发送对应响应。
 * @param[in] action_id 入站 AT 命令字。
 * @param[in] payload 入站命令载荷起始地址，命令无载荷时可为 NULL。
 * @param[in] len 入站命令载荷的字节数。
 * @param[in] ctx 注册处理器时附带的上下文，本实现不使用。
 * @return 无返回值。
 */
void ai_dialogue_on_at_frame(uint16_t action_id, const uint8_t *payload, uint16_t len, void *ctx)
{
    (void)ctx;

    switch (action_id)
    {
    /* 模组查询当前对话状态。 */
    case AT_CMD_DIALOGUE_STATUS_REQ:
        handle_dialogue_status_req();
        break;
    /* 模组要求打断当前云端回复。 */
    case AT_CMD_AUDIO_INTERUPTION_REQ:
        handle_audio_interrupt_req();
        break;
    /* 模组设置麦克风与扬声器总开关。 */
    case AT_CMD_MIC_ENABLE_REQ:
        handle_mic_enable(payload, len);
        break;
    /* 模组要求停止当前对话。 */
    case AT_CMD_AUDIO_STOP_REQ:
        handle_audio_stop_req();
        break;
    /* 模组设置字幕转发开关。 */
    case AT_CMD_TTS_ENABLE_REQ:
        handle_tts_enable_req(payload, len);
        break;
    /* 模组要求云端播报一段文本。 */
    case AT_CMD_TEXT2SPEECH_REQ:
        handle_text_to_speech(payload, len);
        break;
    /* 未定义命令只记录日志。 */
    default:
        joyinside_log_warn(TAG, "Unhandled dialogue command 0x%04X", action_id);
        break;
    }
}
