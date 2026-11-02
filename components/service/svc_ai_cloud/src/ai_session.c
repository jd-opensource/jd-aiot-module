/*
 * AI 对话会话状态机：累积 TEXT 数据并解析拼接 JSON，按 contentType 分派事件，
 * 将 BINARY 数据送入播放器。帧缓冲与消息分派位于 WebSocket 任务，
 * 会话门状态还会被事件、计时器及 AT 收尾路径访问。
 */

#include "ai_session.h"

#include <string.h>

#include "sdkconfig.h" /* CONFIG_WAKEUP_WORD 配置 */

#include "joyinside_log.h"

#include "cJSON.h"

#include "app_mem.h"
#include "ai_chat_timer.h"       /* ai_chat_timer_tick() 声明 */
#include "ai_outbound.h"         /* CLIENT_INTERRUPT（唤醒词去重） */
#include "ai_dialogue.h"         /* 字幕转发与会话结束统一入口 */
#include "drv_us673.h"           /* 播放通道与 DRV_US673_FEED_MAX_LEN */
#include "ai_book.h"             /* AUDIO_BOOK 下行路由与恢复 */
#include "joyinside_json_dump.h" /* 完整 RX 帧转储 */

/* 日志模块标签，用于标识会话状态机输出。 */
static const char *TAG = "ai_session";

/* WS 文本流最大累积长度；超长或乱码帧将被丢弃。 */
#define WS_FRAME_MAX (24 * 1024 + 512)

/* 单轮对话唤醒词去重，必须与 US673 KWS 模型一致。
   唯一来源为 Kconfig.projbuild 中的 CONFIG_WAKEUP_WORD。 */
#define AI_WAKEUP_WORD CONFIG_WAKEUP_WORD

/* contentType 标签（顶层 "contentType"） */
#define T_EVENT "EVENT"
#define T_TTS "TTS"
#define T_ASR "ASR"
#define T_AGENT "AGENT"
#define T_ACTIVITY "ACTIVITY"
#define T_PONG "PONG"
#define T_BOOK "AUDIO_BOOK"

/* EVENT eventType 标签（contentType=EVENT 下的 content.eventType） */
#define ET_D_CFG_BOT "CFG_BOT_EVENT"
#define ET_D_CHAT_UPDATED "SERVER_VOICE_CHAT_UPDATED"
#define ET_D_AGENT_START "CALL_AGENT_START_EVENT"
#define ET_D_EMPTY_CONTENT "EMPTY_CONTENT"
#define ET_D_TTS_SENTENCE_START "TTS_SENTENCE_START"
#define ET_D_TTS_COMPLETE "TTS_COMPLETE"
#define ET_D_COMPLETE "COMPLETE"
#define ET_D_INTERRUPTED "CALL_AGENT_INTERRUPTED"
#define ET_D_INTERRUPT "INTERRUPT"
#define ET_D_VOICE_CHAT_EXIT "VOICE_CHAT_EXIT_EVENT"
#define ET_D_CALL_INTENT_END "CALL_INTENT_END_EVENT"

typedef struct
{
    const char *name;        /* 云端类型标签。 */
    void (*func)(cJSON *obj); /* 对应 JSON 处理函数。 */
} process_table_t;

/* WS 任务私有文本累积缓冲区，仅拼接 TEXT 数据。 */
static char *s_text_data;
/* 文本累积缓冲区当前有效字节数。 */
static int s_text_data_len;

/* 上行就绪门：WS 任务收到 SERVER_VOICE_CHAT_UPDATED 后置位，
   重连握手或离线唤醒时清除；属于连接级状态，上行任务无锁读取。 */
static volatile bool s_chat_ready;

/* 云端退出门：会话收尾路径置位，下一次开始轮次（ai_session_begin_round）
   时清除。置位期间 WS 任务丢弃尾随云端 TTS/事件，跨任务无锁访问。 */
static volatile bool s_chat_exited;

/* 打断静音门：用户唤醒打断时置位，下一轮开始（CALL_AGENT_START_EVENT）或
   新轮次开始（ai_session_begin_round）时清除。置位期间 WS 任务丢弃被
   中断轮次迟到的云音频与字幕，避免唤醒后继续播放旧回复；跨任务无锁访问。 */
static volatile bool s_interrupt_muted;

/**
 * @brief 查询当前会话是否允许发送上行音频。
 *
 * @return true 表示云端会话已就绪，false 表示尚未就绪。
 */
bool ai_session_is_chat_ready(void)
{
    /* 返回当前上行就绪状态。 */
    return s_chat_ready;
}

/**
 * @brief 清除会话上行就绪门。
 *
 * @return 无返回值。
 */
void ai_session_clear_ready(void)
{
    /* 关闭上行就绪门。 */
    s_chat_ready = false;
}

/**
 * @brief 开始新的对话轮次，重新打开下行门并解除打断静音。
 *
 * @note 上行就绪门是连接级状态，本函数不清除它。
 *
 * @return 无返回值。
 */
void ai_session_begin_round(void)
{
    /* 新一轮不再丢弃下行数据。 */
    s_chat_exited = false;
    /* 新一轮没有被打断的轮次，恢复接收云音频。 */
    s_interrupt_muted = false;
}

/**
 * @brief 设置云端会话退出门状态。
 *
 * @param[in] exited true 表示丢弃会话尾随数据，false 表示允许处理下行数据。
 * @return 无返回值。
 */
void ai_session_set_chat_exited(bool exited)
{
    /* 更新云端会话退出门。 */
    s_chat_exited = exited;
}

/**
 * @brief 设置打断静音门状态，丢弃被中断轮次迟到的云音频与字幕。
 *
 * @param[in] muted true 表示丢弃被中断轮次迟到的云音频与字幕，false 表示允许送入播放器。
 * @return 无返回值。
 */
void ai_session_set_interrupt_muted(bool muted)
{
    /* 更新打断静音门。 */
    s_interrupt_muted = muted;
}

/**
 * @brief 根据 UTF-8 首字节计算字符字节数。
 *
 * @param[in] c UTF-8 字符的首字节。
 * @return 识别到的字符字节数；无效首字节按单字节处理。
 */
static int utf8_clen(unsigned char c)
{
    /* 首字节低于 0x80 时为单字节 ASCII。 */
    /* 首字节小于 0x80 时按单字节 ASCII 处理。 */
    if (c < 0x80)
    {
        return 1;
    }
    /* 最高三位匹配 110 时为双字节字符。 */
    /* 首字节高三位为 110 时按双字节字符处理。 */
    if ((c & 0xE0) == 0xC0)
    {
        return 2;
    }
    /* 最高四位匹配 1110 时为三字节字符。 */
    /* 首字节高四位为 1110 时按三字节字符处理。 */
    if ((c & 0xF0) == 0xE0)
    {
        return 3;
    }
    /* 最高五位匹配 11110 时为四字节字符。 */
    /* 首字节高五位为 11110 时按四字节字符处理。 */
    if ((c & 0xF8) == 0xF0)
    {
        return 4;
    }
    return 1;
}

/**
 * @brief 判断识别文本是否仅由一个或多个唤醒词组成。
 *
 * @param[in] text 待检查的 UTF-8 识别文本。
 * @return true 表示仅包含完整唤醒词，false 表示输入无效或包含其他内容。
 */
static bool asr_is_wakeword_only(const char *text)
{
    /* 校验唤醒词配置与输入。 */
    const char *w = AI_WAKEUP_WORD; /* 配置的唤醒词字符串。 */
    int wlen = (int)strlen(w);      /* 唤醒词总字节数。 */
    /* 输入文本为空，或配置的唤醒词长度为零时无法匹配。 */
    if (!text || wlen == 0)
    {
        return false;
    }
    /* 遍历中文字符并逐段匹配重复唤醒词。 */
    int wi = 0;                                    /* 当前唤醒词匹配偏移。 */
    int full = 0;                                  /* 已完整匹配的唤醒词数量。 */
    const unsigned char *p = (const unsigned char *)text; /* 当前 UTF-8 扫描位置。 */
    while (*p)
    {
        int clen = utf8_clen(*p); /* 当前字符的字节数。 */
        /* k 表示当前字符内待校验的续字节偏移。 */
        for (int k = 1; k < clen; k++)
        {
            /* 当前续字节为字符串终止符时，说明 UTF-8 字符被截断。 */
            if (!p[k])
            {
                return false; /* UTF-8 字符被截断 */
            }
        }
        /* 首字节不低于 0xE4 且不高于 0xE9 时，才按 CJK 基本区汉字参与匹配。 */
        if (p[0] >= 0xE4 && p[0] <= 0xE9)
        {
            /* 当前匹配偏移加字符长度超过唤醒词长度时判定不匹配。 */
            if (wi + clen > wlen)
            {
                return false;
            }
            /* 当前文本字符与唤醒词对应字节不一致时判定不匹配。 */
            if (memcmp(p, w + wi, clen) != 0)
            {
                return false;
            }
            wi += clen;
            /* 匹配偏移达到唤醒词总长度时记为一次完整匹配。 */
            if (wi == wlen)
            {
                wi = 0;
                full++;
            }
        }
        p += clen;
    }
    /* 确认至少完整匹配一次且无残缺尾段。 */
    return (full >= 1 && wi == 0);
}

/* ── EVENT 处理器（contentType=EVENT 下的 content.eventType）───────────── */

/** @brief 接收机器人配置事件。 @param[in] eventData_obj 事件数据，当前未使用。 @return 无返回值。 */
static void e_cfg_func(cJSON *eventData_obj)
{
    /* 接收配置事件，当前无需处理。 */
    (void)eventData_obj;
}

/** @brief 处理配置更新回执并打开连接级上行门。 @param[in] eventData_obj 事件数据，当前未使用。 @return 无返回值。 */
static void e_chat_update_func(cJSON *eventData_obj)
{
    /* 打开连接级上行门；本回执不再承担开轮职责，下行门与打断静音由开轮路径清除。 */
    (void)eventData_obj;
    s_chat_ready = true;
    s_chat_exited = false; /* 回执到达说明连接已恢复，清掉遗留的下行门 */
    s_interrupt_muted = false; /* 回执之后不再丢弃云音频 */
    joyinside_log_info(TAG, "chat_ready opened (SERVER_VOICE_CHAT_UPDATED)");
}

/** @brief 接收智能体启动事件并解除打断静音门。 @param[in] eventData_obj 事件数据，当前未使用。 @return 无返回值。 */
static void e_agent_start_func(cJSON *eventData_obj)
{
    /* 智能体启动标志新一轮开始，清除打断静音门以接收本轮云音频。 */
    (void)eventData_obj;
    s_interrupt_muted = false;
}

/** @brief 接收空内容事件。 @param[in] eventData_obj 事件数据，当前未使用。 @return 无返回值。 */
static void e_empty_content_func(cJSON *eventData_obj)
{
    /* 接收空内容事件，当前无需处理。 */
    (void)eventData_obj;
}

/** @brief 转发 TTS 句首字幕。 @param[in] eventData_obj 含 text 字段的事件数据。 @return 无返回值。 */
static void e_tts_sentence_start_func(cJSON *eventData_obj)
{
    /* 过滤已结束会话并校验字幕文本。 */
    /* 会话退出门已置位时丢弃当前迟到消息。 */
    if (s_chat_exited)
    {
        return; /* 会话已结束，丢弃告别字幕 */
    }
    /* 用户唤醒打断后丢弃被中断轮次迟到的字幕，与音频使用同一门控。 */
    if (s_interrupt_muted)
    {
        return; /* 本轮已被打断，丢弃旧回复字幕 */
    }
    /* 事件数据对象为空时无法读取业务字段，直接丢弃。 */
    if (!eventData_obj)
    {
        joyinside_log_err(TAG, "TTS_SENTENCE_START without eventData, drop.");
        return;
    }
    cJSON *text_obj = cJSON_GetObjectItem(eventData_obj, "text"); /* TTS 字幕文本节点。 */
    /* 字幕节点不存在、节点不是字符串，或字符串指针为空时丢弃字幕。 */
    if (!text_obj || !cJSON_IsString(text_obj) || text_obj->valuestring == NULL)
    {
        joyinside_log_warn(TAG, "TTS_SENTENCE_START text empty.");
        return;
    }
    /* 记录并向模组屏幕转发字幕。 */
    joyinside_log_info(TAG, "TTS: %s", text_obj->valuestring);
    ai_dialogue_forward_tts(text_obj->valuestring, (int)strlen(text_obj->valuestring));
}

/** @brief 处理 TTS 完成并通知播放排空。 @param[in] eventData_obj 事件数据，当前未使用。 @return 无返回值。 */
static void e_tts_complete_func(cJSON *eventData_obj)
{
    /* 过滤已结束会话及有声书占用期的旧回复。 */
    (void)eventData_obj;
    /* 会话退出门已置位时丢弃当前迟到消息。 */
    if (s_chat_exited)
    {
        return; /* 会话已结束，不上报发送完成或重启静默计时 */
    }
    /* 有声书正文占用播放器时忽略旧对话的 TTS 完成事件。 */
    if (ai_book_body_is_streaming())
    {
        joyinside_log_info(TAG, "TTS_COMPLETE: book body owns player, ignore stale reply completion");
        ai_chat_timer_tick();
        return;
    }
    /* 通知回复已入队并刷新静默窗口。 */
    joyinside_log_info(TAG, "TTS_COMPLETE: reply fully queued, let US673 drain");
    drv_us673_reply_all_sent();
    ai_chat_timer_tick();
}

/** @brief 处理对话轮次完成并尝试恢复有声书。 @param[in] eventData_obj 事件数据，当前未使用。 @return 无返回值。 */
static void e_complete_func(cJSON *eventData_obj)
{
    /* 忽略已结束会话，否则在轮次完成后恢复有声书。 */
    (void)eventData_obj;
    /* 会话退出门已置位时丢弃当前迟到消息。 */
    if (s_chat_exited)
    {
        return; /* 会话已结束，跳过恢复和轮次收尾 */
    }
    joyinside_log_info(TAG, "COMPLETE: dialog round finished");
    ai_book_resume();
}

/** @brief 记录智能体轮次被打断事件。 @param[in] eventData_obj 事件数据，当前未使用。 @return 无返回值。 */
static void e_interrupted_func(cJSON *eventData_obj)
{
    /* 轮次打断时保留连接级就绪门。 */
    (void)eventData_obj;
    joyinside_log_info(TAG, "CALL_AGENT_INTERRUPTED (round-level; chat_ready left open)");
}

/** @brief 处理云端打断并重置上一轮播放。 @param[in] eventData_obj 事件数据，当前未使用。 @return 无返回值。 */
static void e_interrupt_func(cJSON *eventData_obj)
{
    /* 会话仍有效时清理上一轮播放。 */
    (void)eventData_obj;
    /* 会话退出门已置位时丢弃当前迟到消息。 */
    if (s_chat_exited)
    {
        return; /* 会话已结束，无需清理上一轮播放 */
    }
    joyinside_log_info(TAG, "INTERRUPT: reset previous round playback");
    drv_us673_play_reset();
    drv_us673_play_end();
}

/** @brief 处理云端会话退出并执行本地收尾。 @param[in] eventData_obj 事件数据，当前未使用。 @return 无返回值。 */
static void e_chat_exit_func(cJSON *eventData_obj)
{
    /* 已由静默超时或其他终态完成收尾时，丢弃迟到的云端退出事件，避免重复播放退出提示。 */
    if (s_chat_exited)
    {
        return;
    }

    /* 关闭下行门并通过统一入口结束会话。 */
    (void)eventData_obj;
    s_chat_exited = true;
    ai_dialogue_end_session(false);
    /* 按上下文恢复有声书或播放退出提示。 */
    /* 存在有声书续播请求时优先恢复断点播放。 */
    if (ai_book_has_resume_pending())
    {
        ai_book_resume();
    }
    /* 不存在有声书续播请求时播放会话退出提示。 */
    else
    {
        drv_us673_play_prompt("voice_exit.mp3");
    }
    joyinside_log_info(TAG, "VOICE_CHAT_EXIT: session torn down");
}

/** @brief 接收意图结束事件。 @param[in] eventData_obj 事件数据，当前未使用。 @return 无返回值。 */
static void e_call_end_func(cJSON *eventData_obj)
{
    /* 接收意图结束事件，当前无需处理。 */
    (void)eventData_obj;
}

/* EVENT 类型标签到处理函数的映射表。 */
static const process_table_t event_process_table[] =
{
    { ET_D_CFG_BOT,            e_cfg_func },
    { ET_D_CHAT_UPDATED,       e_chat_update_func },
    { ET_D_AGENT_START,        e_agent_start_func },
    { ET_D_EMPTY_CONTENT,      e_empty_content_func },
    { ET_D_TTS_SENTENCE_START, e_tts_sentence_start_func },
    { ET_D_TTS_COMPLETE,       e_tts_complete_func },
    { ET_D_COMPLETE,           e_complete_func },
    { ET_D_INTERRUPTED,        e_interrupted_func },
    { ET_D_INTERRUPT,          e_interrupt_func },
    { ET_D_VOICE_CHAT_EXIT,    e_chat_exit_func },
    { ET_D_CALL_INTENT_END,    e_call_end_func },
};

/* ── contentType 处理器 ────────────────────────────────────────────────── */

/** @brief 分派 EVENT 子事件。 @param[in] content_obj EVENT 内容对象。 @return 无返回值。 */
static void d_event_func(cJSON *content_obj)
{
    /* 校验并提取事件类型及数据。 */
    /* 内容对象为空时无法解析消息，直接丢弃。 */
    if (!content_obj)
    {
        joyinside_log_err(TAG, "EVENT without content obj, drop.");
        return;
    }
    cJSON *type_obj = cJSON_GetObjectItem(content_obj, "eventType"); /* 当前消息的子事件类型节点。 */
    /* 事件类型节点不存在、节点不是字符串，或字符串指针为空时丢弃消息。 */
    if (!type_obj || !cJSON_IsString(type_obj) || type_obj->valuestring == NULL)
    {
        joyinside_log_debug(TAG, "EVENT without eventType, drop.");
        return;
    }
    cJSON *event_data = cJSON_GetObjectItem(content_obj, "eventData"); /* 传给子事件处理器的数据节点。 */
    /* i 表示当前检查的 EVENT 映射表索引。 */
    for (int i = 0; i < sizeof(event_process_table) / sizeof(process_table_t); i++)
    {
        /* 收到的事件类型与当前表项名称一致时调用对应处理器。 */
        if (strcmp(type_obj->valuestring, event_process_table[i].name) == 0)
        {
            joyinside_log_info(TAG, "event %s", event_process_table[i].name);
            event_process_table[i].func(event_data);
        }
    }
}

/** @brief 校验内联 TTS 音频字段。 @param[in] audio_obj TTS 内容对象。 @return 无返回值。 */
static void d_tts_func(cJSON *audio_obj)
{
    /* 校验内联 TTS 数据，仅记录未启用的 Base64 路径。 */
    /* TTS 内容对象为空时无法读取内联音频，直接丢弃。 */
    if (!audio_obj)
    {
        joyinside_log_err(TAG, "TTS without content obj, drop.");
        return;
    }
    cJSON *audioBase64 = cJSON_GetObjectItem(audio_obj, "audioBase64"); /* 内联音频 Base64 节点。 */
    /* 音频节点不存在、节点不是字符串，或字符串指针为空时忽略内联音频。 */
    if (!audioBase64 || !cJSON_IsString(audioBase64) || audioBase64->valuestring == NULL)
    {
        joyinside_log_debug(TAG, "TTS without audioBase64.");
        return;
    }
    joyinside_log_debug(TAG, "TTS audioBase64 len=%d (inline path unused).", (int)strlen(audioBase64->valuestring));
}

/** @brief 处理并转发 ASR 文本。 @param[in] content_obj ASR 内容对象。 @return 无返回值。 */
static void d_asr_func(cJSON *content_obj)
{
    /* 过滤已结束会话并刷新有效活动计时。 */
    /* 会话退出门已置位时丢弃当前迟到消息。 */
    if (s_chat_exited)
    {
        return; /* 会话已结束，不因迟到 ASR 刷新静默窗口 */
    }
    ai_chat_timer_tick();

    /* 校验识别类型和文本。 */
    /* 内容对象为空时无法解析消息，直接丢弃。 */
    if (!content_obj)
    {
        joyinside_log_err(TAG, "ASR without content obj, drop.");
        return;
    }
    cJSON *textType_obj = cJSON_GetObjectItem(content_obj, "textType"); /* ASR 文本阶段类型节点。 */
    /* 文本阶段节点不存在、节点不是字符串，或字符串指针为空时丢弃 ASR。 */
    if (!textType_obj || !cJSON_IsString(textType_obj) || !textType_obj->valuestring)
    {
        joyinside_log_err(TAG, "ASR without textType.");
        return;
    }
    cJSON *text_obj = cJSON_GetObjectItem(content_obj, "text"); /* ASR 识别文本节点。 */
    /* 文本节点不存在、节点不是字符串、字符串指针为空，或字符串长度为零时丢弃 ASR。 */
    if (!text_obj || !cJSON_IsString(text_obj) || !text_obj->valuestring || strlen(text_obj->valuestring) == 0)
    {
        joyinside_log_warn(TAG, "ASR text empty.");
        return;
    }
    /* 记录并向模组屏幕转发识别文本。 */
    joyinside_log_info(TAG, "ASR(%d): %s", (int)strlen(text_obj->valuestring), text_obj->valuestring);
    ai_dialogue_forward_asr(text_obj->valuestring, (int)strlen(text_obj->valuestring));

    /* 最终文本按唤醒词打断或正常指令分流。 */
    /* 文本阶段与 IS_FINAL 前缀匹配时按最终识别结果处理。 */
    if (strncmp(textType_obj->valuestring, "IS_FINAL", strlen(textType_obj->valuestring)) == 0)
    {
        joyinside_log_debug(TAG, "ASR IS_FINAL");
        /* 设备处于单轮模式，且识别文本仅含唤醒词时仅发送打断。 */
        if (!drv_us673_is_multi_dialogue() && asr_is_wakeword_only(text_obj->valuestring))
        {
            joyinside_log_info(TAG, "single-turn: ASR is wake-word only, pure barge-in, no reply");
            ai_outbound_send_interrupt();
            return;
        }
        /* 正常最终文本播放确认音，并按模式阻塞上行。 */
        drv_us673_play_prompt("s.mp3");
        /* 设备处于单轮模式时阻塞后续上行音频。 */
        if (!drv_us673_is_multi_dialogue())
        {
            drv_us673_uplink_block_begin();
        }
    }
}

/** @brief 记录智能体事件。 @param[in] content 智能体内容对象。 @return 无返回值。 */
static void d_agent_func(cJSON *content)
{
    /* 校验并记录可识别的智能体事件类型。 */
    /* 智能体内容对象为空时无事件可记录，直接返回。 */
    if (!content)
    {
        return;
    }
    cJSON *eventType_obj = cJSON_GetObjectItem(content, "eventType"); /* 智能体事件类型节点。 */
    /* 智能体事件类型节点不存在、节点不是字符串，或字符串指针为空时丢弃消息。 */
    if (!eventType_obj || !cJSON_IsString(eventType_obj) || eventType_obj->valuestring == NULL)
    {
        joyinside_log_debug(TAG, "AGENT without eventType.");
        return;
    }
    joyinside_log_debug(TAG, "AGENT event: %s", eventType_obj->valuestring);
}

/** @brief 接收活动消息。 @param[in] content 活动内容对象，当前未使用。 @return 无返回值。 */
static void d_activity_func(cJSON *content)
{
    /* 接收活动消息，当前无需处理。 */
    (void)content;
}

/** @brief 接收 PONG 消息。 @param[in] content PONG 内容对象，当前未使用。 @return 无返回值。 */
static void d_pong_func(cJSON *content)
{
    /* 接收 PONG 消息，当前无需处理。 */
    (void)content;
}

/* ── AUDIO_BOOK 子事件处理器（contentType=AUDIO_BOOK 下的 content.eventType）── */

#define ET_B_PLAY "AUDIO_BOOK_PLAY"
#define ET_B_STOP "AUDIO_BOOK_STOP"
#define ET_B_PANG "AUDIO_BOOK_PANG" /* 服务端保活确认，不是 PONG */

/** @brief 处理有声书播放事件。 @param[in] eventData_obj 播放参数对象。 @return 无返回值。 */
static void b_play_func(cJSON *eventData_obj)
{
    /* 校验播放事件及必需字段。 */
    /* 事件数据对象为空时无法读取业务字段，直接丢弃。 */
    if (!eventData_obj)
    {
        joyinside_log_err(TAG, "book play without eventData, drop.");
        return;
    }
    cJSON *id_obj = cJSON_GetObjectItem(eventData_obj, "bookId"); /* 书籍标识节点。 */
    cJSON *chapter_id_obj = cJSON_GetObjectItem(eventData_obj, "chapterId"); /* 章节标识节点。 */
    cJSON *audio_url_obj = cJSON_GetObjectItem(eventData_obj, "audioURL"); /* 音频下载地址节点。 */
    /* 书籍标识不是字符串或为空、章节标识不是字符串或为空、音频地址不是字符串或为空时拒绝播放。 */
    if (!cJSON_IsString(id_obj) || !id_obj->valuestring || !cJSON_IsString(chapter_id_obj) ||
        !chapter_id_obj->valuestring || !cJSON_IsString(audio_url_obj) || !audio_url_obj->valuestring)
    {
        joyinside_log_err(TAG, "book play: bookId/chapterId/audioURL missing, drop.");
        return;
    }
    /* 解析可选播放参数并记录书籍信息。 */
    cJSON *tts_obj = cJSON_GetObjectItem(eventData_obj, "includeTTS"); /* 是否包含 TTS 的可选节点。 */
    bool include_tts = cJSON_IsBool(tts_obj) ? cJSON_IsTrue(tts_obj) : true; /* 是否播放随附 TTS。 */
    cJSON *duration_obj = cJSON_GetObjectItem(eventData_obj, "totalLength"); /* 总时长可选节点。 */
    int duration_s = cJSON_IsNumber(duration_obj) && duration_obj->valueint > 0 ? duration_obj->valueint : 0; /* 有效总时长秒数。 */

    cJSON *name_obj = cJSON_GetObjectItem(eventData_obj, "bookName"); /* 书名可选节点。 */
    cJSON *cname_obj = cJSON_GetObjectItem(eventData_obj, "chapterName"); /* 章节名可选节点。 */
    joyinside_log_info(TAG, "book play: %s(%s) chapter=%s(%s) includeTTS=%d duration=%ds",
                       cJSON_IsString(name_obj) ? name_obj->valuestring : "?", id_obj->valuestring,
                       cJSON_IsString(cname_obj) ? cname_obj->valuestring : "?", chapter_id_obj->valuestring,
                       include_tts, duration_s);

    /* 启动有声书播放。 */
    ai_book_start(id_obj->valuestring, chapter_id_obj->valuestring, audio_url_obj->valuestring, include_tts,
                  duration_s);
}

/** @brief 处理有声书停止事件。 @param[in] eventData_obj 事件数据，当前未使用。 @return 无返回值。 */
static void b_stop_func(cJSON *eventData_obj)
{
    /* 处理云端有声书停止事件。 */
    (void)eventData_obj;
    joyinside_log_info(TAG, "book stop (from cloud).");
    ai_book_stop();
}

/** @brief 接收有声书保活确认。 @param[in] eventData_obj 事件数据，当前未使用。 @return 无返回值。 */
static void b_pang_func(cJSON *eventData_obj)
{
    /* 确认链路存活，无需额外处理。 */
    (void)eventData_obj;
}

/* 有声书事件标签到处理函数的映射表。 */
static const process_table_t book_process_table[] =
{
    { ET_B_PLAY, b_play_func },
    { ET_B_STOP, b_stop_func },
    { ET_B_PANG, b_pang_func },
};

/** @brief 分派有声书子事件。 @param[in] content_obj 有声书内容对象。 @return 无返回值。 */
static void d_book_func(cJSON *content_obj)
{
    /* 校验有声书子事件类型。 */
    /* 内容对象为空时无法解析消息，直接丢弃。 */
    if (!content_obj)
    {
        joyinside_log_err(TAG, "AUDIO_BOOK without content obj, drop.");
        return;
    }
    cJSON *type_obj = cJSON_GetObjectItem(content_obj, "eventType"); /* 当前消息的子事件类型节点。 */
    /* 事件类型节点不存在、节点不是字符串，或字符串指针为空时丢弃消息。 */
    if (!type_obj || !cJSON_IsString(type_obj) || type_obj->valuestring == NULL)
    {
        joyinside_log_debug(TAG, "AUDIO_BOOK without eventType, drop.");
        return;
    }
    /* 降噪记录状态事件并分派处理器。 */
    /* 事件类型不是高频保活确认时才输出接收日志。 */
    if (strcmp(type_obj->valuestring, "AUDIO_BOOK_PANG") != 0)
    {
        joyinside_log_info(TAG, "AUDIO_BOOK recv: eventType=%s", type_obj->valuestring);
    }
    cJSON *event_data = cJSON_GetObjectItem(content_obj, "eventData"); /* 传给子事件处理器的数据节点。 */
    /* i 表示当前检查的有声书事件映射表索引。 */
    for (int i = 0; i < sizeof(book_process_table) / sizeof(process_table_t); i++)
    {
        /* 收到的有声书事件类型与当前表项名称一致时调用对应处理器。 */
        if (strcmp(type_obj->valuestring, book_process_table[i].name) == 0)
        {
            book_process_table[i].func(event_data);
            break;
        }
    }
}

/* 顶层内容类型到处理函数的映射表。 */
static const process_table_t content_process_table[] =
{
    { T_EVENT,    d_event_func },
    { T_TTS,      d_tts_func },
    { T_ASR,      d_asr_func },
    { T_AGENT,    d_agent_func },
    { T_ACTIVITY, d_activity_func },
    { T_PONG,     d_pong_func },
    { T_BOOK,     d_book_func },
};

/** @brief 校验并分派云端 JSON 消息。 @param[in] root 待处理且由本函数释放的 JSON 根对象。 @return 无返回值。 */
static void cloud_recv_process(cJSON *root)
{
    /* 校验响应状态和内容类型。 */
    cJSON *code = cJSON_GetObjectItem(root, "code"); /* 云端响应状态码节点。 */
    /* 状态码节点不存在或不是数字时无法确认响应成功，终止分派。 */
    if (!code || !cJSON_IsNumber(code))
    {
        joyinside_log_debug(TAG, "no code field.");
        goto process_end;
    }
    /* 状态码数值不是 200 时按云端失败响应终止分派。 */
    if (code->valueint != 200)
    {
        joyinside_log_debug(TAG, "code != 200: %d", code->valueint);
        goto process_end;
    }
    cJSON *content_type_obj = cJSON_GetObjectItem(root, "contentType"); /* 顶层内容类型节点。 */
    /* 内容类型节点不存在、节点不是字符串，或字符串指针为空时终止分派。 */
    if (!content_type_obj || !cJSON_IsString(content_type_obj) || content_type_obj->valuestring == NULL)
    {
        joyinside_log_err(TAG, "no contentType, drop.");
        goto process_end;
    }
    /* 按内容类型分派消息。 */
    cJSON *content_obj = cJSON_GetObjectItem(root, "content"); /* 待分派的消息内容节点。 */
    /* i 表示当前检查的顶层内容映射表索引。 */
    for (int i = 0; i < sizeof(content_process_table) / sizeof(process_table_t); i++)
    {
        /* 收到的内容类型与当前表项名称一致时调用对应处理器。 */
        if (strcmp(content_process_table[i].name, content_type_obj->valuestring) == 0)
        {
            content_process_table[i].func(content_obj);
            break;
        }
    }

process_end:
    /* 统一释放 JSON 根对象。 */
    /* JSON 根对象非空时释放其所有权。 */
    if (root)
    {
        cJSON_Delete(root);
    }
}

/** @brief 判断消息是否为有声书保活确认。 @param[in] root JSON 根对象。 @return true 表示保活确认，否则返回 false。 */
static bool is_audio_book_pang(const cJSON *root)
{
    /* 判断消息是否为有声书心跳确认。 */
    const cJSON *content_type = cJSON_GetObjectItem(root, "contentType"); /* 顶层内容类型节点。 */
    const cJSON *content = cJSON_GetObjectItem(root, "content"); /* 顶层内容节点。 */
    const cJSON *event_type = cJSON_GetObjectItem(content, "eventType"); /* 内容中的事件类型节点。 */

    return cJSON_IsString(content_type) && content_type->valuestring &&
           strcmp(content_type->valuestring, T_BOOK) == 0 && cJSON_IsString(event_type) && event_type->valuestring &&
           strcmp(event_type->valuestring, ET_B_PANG) == 0;
}

/* ── WS DATA 帧入口 ────────────────────────────────────────────────────── */

/** @brief 累积并解析 WebSocket 文本数据。 @param[in] data WebSocket 文本帧。 @return 无返回值。 */
static void ws_handle_text(const esp_websocket_event_data_t *data)
{
    /* 校验接收缓冲区和帧长度。 */
    /* 文本累积缓冲区尚未分配时丢弃文本帧。 */
    if (!s_text_data)
    {
        joyinside_log_err(TAG, "TEXT frame before ai_session_init, drop.");
        return;
    }
    /* 完整消息声明长度超过缓冲上限时丢弃文本帧。 */
    if (data->payload_len > WS_FRAME_MAX)
    {
        joyinside_log_warn(TAG, "WS text frame too large (%d > %d), drop.", data->payload_len, WS_FRAME_MAX);
        return;
    }
    /* 当前帧长度与已累积长度之和达到缓冲上限时清空累积数据。 */
    if ((data->data_len + s_text_data_len) >= WS_FRAME_MAX)
    {
        joyinside_log_warn(TAG, "recv json too large, drop accumulated data.");
        s_text_data_len = 0;
        return;
    }

    /* 追加 TEXT 数据并保持字符串终止；续帧操作码不会进入此函数。 */
    memcpy(s_text_data + s_text_data_len, data->data_ptr, data->data_len);
    s_text_data_len += data->data_len;
    s_text_data[s_text_data_len] = '\0';

    /* 循环解析并分派缓冲区中的完整 JSON。 */
    char *parse_ptr = NULL; /* 当前 JSON 解析结束位置。 */
    while (1)
    {
        cJSON *root_obj = cJSON_ParseWithOpts((const char *)s_text_data, (const char **)&parse_ptr, 1); /* 当前解析出的根对象。 */
        /* 本轮成功解析出完整 JSON 根对象时进行分派。 */
        if (root_obj)
        {
            /* 除每秒有声书心跳外，输出完整帧。 */
            char saved = *parse_ptr; /* 解析边界处暂存的原字符。 */
            *parse_ptr = '\0';
            /* 当前消息不是高频有声书保活确认时输出完整 JSON。 */
            if (!is_audio_book_pang(root_obj))
            {
                joyinside_json_dump(TAG, s_text_data);
            }
            *parse_ptr = saved;
            cloud_recv_process(root_obj);
            s_text_data_len -= (int)(parse_ptr - s_text_data);
            /* 分派后仍有未消费文本时将其移至缓冲区起始位置。 */
            if (s_text_data_len > 0)
            {
                memmove(s_text_data, parse_ptr, s_text_data_len);
            }
            /* 分派后没有剩余文本时结束解析循环。 */
            else
            {
                break;
            }
        }
        /* 本轮未解析出完整 JSON 时保留或清理累积数据并等待后续帧。 */
        else
        {
            /* 保留未完成 JSON，满缓冲时清空。 */
            /* 未解析出完整 JSON 且缓冲已满时清空累积数据。 */
            if (s_text_data_len == WS_FRAME_MAX)
            {
                s_text_data_len = 0;
            }
            joyinside_log_debug(TAG, "accumulated buffer not yet a complete json.");
            break;
        }
    }
}

/** @brief 将 WebSocket 二进制音频分块送入播放器。 @param[in] data WebSocket 二进制帧。 @return 无返回值。 */
static void ws_handle_binary(const esp_websocket_event_data_t *data)
{
    /* 过滤会话结束后的迟到音频。 */
    /* 会话退出门已置位时丢弃当前迟到消息。 */
    if (s_chat_exited)
    {
        return; /* 会话已结束，丢弃尾随 TTS MP3 */
    }
    /* 用户唤醒打断后丢弃被中断轮次迟到的云音频，唤醒后不再续播旧回复。 */
    if (s_interrupt_muted)
    {
        return; /* 本轮已被打断，丢弃旧回复 MP3 */
    }
    /* 刷新静默窗口并分块送入播放器。 */
    ai_chat_timer_tick();

    const uint8_t *p = (const uint8_t *)data->data_ptr; /* 当前待发送音频位置。 */
    int remaining = data->data_len; /* 尚未送入播放器的字节数。 */
    while (remaining > 0)
    {
        int chunk = remaining > DRV_US673_FEED_MAX_LEN ? DRV_US673_FEED_MAX_LEN : remaining; /* 本次发送字节数。 */
        drv_us673_play_feed(p, chunk);
        p += chunk;
        remaining -= chunk;
    }
    /* 有音频时通知有声书启动门。 */
    /* 二进制帧含有效音频字节时通知有声书 TTS 门。 */
    if (data->data_len > 0)
    {
        ai_book_on_tts_audio();
    }
}

/** @brief 按操作码分派 WebSocket 数据帧。 @param[in] data WebSocket 数据事件。 @return 无返回值。 */
void ai_session_on_ws_data(const esp_websocket_event_data_t *data)
{
    /* 校验事件，并在 OTA 期间丢弃数据帧。 */
    /* WebSocket 数据事件为空时无法分派，直接返回。 */
    if (!data)
    {
        return;
    }
    /* US673 正在 OTA，且操作码为续帧、文本帧或二进制帧时清空并丢弃业务数据。 */
    if (drv_us673_is_ota_running() && (data->op_code == 0x00 || data->op_code == WS_TRANSPORT_OPCODES_TEXT ||
                                       data->op_code == WS_TRANSPORT_OPCODES_BINARY))
    {
        s_text_data_len = 0;
        return;
    }
    /* 按 WebSocket 操作码分派数据。 */
    switch (data->op_code)
    {
    case 0x00: /* 续帧当前忽略 */
        break;
    case WS_TRANSPORT_OPCODES_TEXT: /* 文本帧 0x01 */
        ws_handle_text(data);
        break;
    case WS_TRANSPORT_OPCODES_BINARY: /* 二进制帧 0x02 */
        ws_handle_binary(data);
        break;
    case WS_TRANSPORT_OPCODES_PING: /* PING 帧 0x09 */
        joyinside_log_info(TAG, "recv ping frame.");
        break;
    case WS_TRANSPORT_OPCODES_PONG: /* PONG 帧 0x0A */
        break;
    case 0x08: /* 关闭帧 */
        joyinside_log_info(TAG, "recv close frame.");
        break;
    default:
        break;
    }
}

/** @brief 初始化会话门及文本累积缓冲区。 @return ESP_OK 表示成功，ESP_ERR_NO_MEM 表示分配失败。 */
esp_err_t ai_session_init(void)
{
    /* 重置会话门和接收长度。 */
    s_chat_ready = false;
    s_chat_exited = false;
    s_interrupt_muted = false;
    s_text_data_len = 0;

    /* 复用既有缓冲区，否则分配并登记内存池。 */
    /* 文本累积缓冲区已存在时直接复用。 */
    if (s_text_data)
    {
        return ESP_OK;
    }
    s_text_data = (char *)app_mem_alloc_psram(WS_FRAME_MAX);
    /* PSRAM 缓冲区分配失败时返回内存不足。 */
    if (!s_text_data)
    {
        joyinside_log_err(TAG, "OOM allocating %d B WS frame buffer.", WS_FRAME_MAX);
        return ESP_ERR_NO_MEM;
    }
    app_mem_pool_register("ai_session_frame", s_text_data, WS_FRAME_MAX);
    return ESP_OK;
}
