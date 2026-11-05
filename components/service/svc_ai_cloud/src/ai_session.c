/* =========================== ai_session 框架卡 ==========================
 * 职责：把云端下行的 WebSocket 帧解析成会话事件，并维护三个会话标志。
 *
 *   来源（入口 1）                                   去向（出口 3）
 * ① ai_ws_client ─► ai_session_on_ws_data ─┬─[文本帧]─► ws_handle_text ─► 分派 ─► 播放/字幕/有声书
 *                                        └─[二进制]─► ws_handle_binary ─► 播放器
 * 三个标志（WS 任务写，其他任务无锁读）：上行可用 s_chat_ready、云端已退出 s_chat_exited、
 *                                    打断静音 s_interrupt_muted
 *
 * [前置条件] ai_session_init 已分配文本累积缓冲区
 * 时序：TEXT 帧累积 → 解析一条 JSON → 按 contentType 查表分派 → 释放根对象 → 继续解析剩余文本
 * 文件职责：ai_session.c 帧累积与解析、事件与内容类型分派、会话标志
 * ====================================================================== */

#include "ai_session.h"

#include <string.h>

#include "sdkconfig.h"           /* CONFIG_WAKEUP_WORD 配置 */

#include "joyinside_log.h"

#include "cJSON.h"

#include "app_mem.h"
#include "ai_chat_timer.h"       /* ai_chat_timer_tick() 声明 */
#include "ai_outbound.h"         /* CLIENT_INTERRUPT（唤醒词去重） */
#include "ai_dialogue.h"         /* 字幕转发与会话结束统一入口 */
#include "drv_us673.h"           /* 播放通道与 DRV_US673_FEED_MAX_LEN */
#include "ai_book.h"             /* AUDIO_BOOK 下行路由与恢复 */
#include "ai_latency_trace.h"    /* X/Y 延迟打点 */
#include "joyinside_json_dump.h" /* 完整 RX 帧转储 */

/* 日志模块标签，用于标识会话状态机输出。 */
static const char *TAG = "ai_session";

/* WS 文本流最大累积长度；超长或乱码帧将被丢弃。 */
#define WS_FRAME_MAX             (24 * 1024 + 512)

/* 连续这么多个文本帧首块都不是 JSON 对象才判定 WS 帧错位，避免服务端偶尔的非 JSON 文本误判。 */
#define AI_SESSION_MISALIGN_ABORT 2

/* 单轮对话唤醒词去重，必须与 US673 KWS 模型一致。
 * 唯一来源为 Kconfig.projbuild 中的 CONFIG_WAKEUP_WORD。 */
#define AI_WAKEUP_WORD           CONFIG_WAKEUP_WORD

/* contentType 标签（顶层 "contentType"） */
#define T_EVENT                  "EVENT"
#define T_TTS                    "TTS"
#define T_ASR                    "ASR"
#define T_AGENT                  "AGENT"
#define T_ACTIVITY               "ACTIVITY"
#define T_PONG                   "PONG"
#define T_BOOK                   "AUDIO_BOOK"

/* EVENT eventType 标签（contentType=EVENT 下的 content.eventType） */
#define ET_D_CFG_BOT             "CFG_BOT_EVENT"
#define ET_D_CHAT_UPDATED        "SERVER_VOICE_CHAT_UPDATED"
#define ET_D_AGENT_START         "CALL_AGENT_START_EVENT"
#define ET_D_EMPTY_CONTENT       "EMPTY_CONTENT"
#define ET_D_TTS_SENTENCE_START  "TTS_SENTENCE_START"
#define ET_D_TTS_COMPLETE        "TTS_COMPLETE"
#define ET_D_COMPLETE            "COMPLETE"
#define ET_D_INTERRUPTED         "CALL_AGENT_INTERRUPTED"
#define ET_D_INTERRUPT           "INTERRUPT"
#define ET_D_VOICE_CHAT_EXIT     "VOICE_CHAT_EXIT_EVENT"
#define ET_D_CALL_INTENT_END     "CALL_INTENT_END_EVENT"

/* AUDIO_BOOK eventType 标签（contentType=AUDIO_BOOK 下的 content.eventType） */
#define ET_B_PLAY                "AUDIO_BOOK_PLAY"
#define ET_B_STOP                "AUDIO_BOOK_STOP"
#define ET_B_PANG                "AUDIO_BOOK_PANG" /* 服务端保活确认，不是 PONG */

typedef struct
{
    const char *name;            /* 云端类型标签。 */
    void (*func)(cJSON *obj);    /* 对应 JSON 处理函数。 */
} process_table_t;

/* WS 任务私有文本累积缓冲区，仅拼接 TEXT 数据。 */
static char *s_text_data;
/* 文本累积缓冲区当前有效字节数。 */
static int s_text_data_len;

/* 连续异常文本帧数，达到阈值后保持并丢弃坏帧续块；只由 WS 任务读写。 */
static int s_misalign_events;

/* 上行可用标志：WS 任务收到 SERVER_VOICE_CHAT_UPDATED 后置 true，
 * 重连握手或离线唤醒时清 false；属于连接级状态，上行任务无锁读取。 */
static volatile bool s_chat_ready;

/* 云端已退出标志：会话结束路径置 true，下一次开始轮次（ai_session_begin_round）
 * 时清 false。为 true 期间 WS 任务丢弃尾随云端 TTS/事件，跨任务无锁访问。 */
static volatile bool s_chat_exited;

/* 打断静音标志：用户唤醒打断时置 true，下一轮开始（CALL_AGENT_START_EVENT）或
 * 新轮次开始（ai_session_begin_round）时清 false。为 true 期间 WS 任务丢弃被
 * 中断轮次迟到的云音频与字幕，避免唤醒后继续播放旧回复；跨任务无锁访问。 */
static volatile bool s_interrupt_muted;

/* ============================ 分派目录 ============================
 * 三张表把云端标签映射到处理函数，表项顺序就是分派顺序。
 * 表前按同序声明处理函数，函数定义集中在文件后半段。
 * ================================================================= */

/* EVENT 子事件处理函数，顺序与 event_process_table 一致。 */
static void e_cfg_func(cJSON *eventData_obj);
static void e_chat_update_func(cJSON *eventData_obj);
static void e_agent_start_func(cJSON *eventData_obj);
static void e_empty_content_func(cJSON *eventData_obj);
static void e_tts_sentence_start_func(cJSON *eventData_obj);
static void e_tts_complete_func(cJSON *eventData_obj);
static void e_complete_func(cJSON *eventData_obj);
static void e_interrupted_func(cJSON *eventData_obj);
static void e_interrupt_func(cJSON *eventData_obj);
static void e_chat_exit_func(cJSON *eventData_obj);
static void e_call_end_func(cJSON *eventData_obj);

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

/* 有声书子事件处理函数，顺序与 book_process_table 一致。 */
static void b_play_func(cJSON *eventData_obj);
static void b_stop_func(cJSON *eventData_obj);
static void b_pang_func(cJSON *eventData_obj);

/* 有声书事件标签到处理函数的映射表。 */
static const process_table_t book_process_table[] =
{
    { ET_B_PLAY, b_play_func },
    { ET_B_STOP, b_stop_func },
    { ET_B_PANG, b_pang_func },
};

/* 顶层内容类型处理函数，顺序与 content_process_table 一致。 */
static void d_event_func(cJSON *content_obj);
static void d_tts_func(cJSON *audio_obj);
static void d_asr_func(cJSON *content_obj);
static void d_agent_func(cJSON *content);
static void d_activity_func(cJSON *content);
static void d_pong_func(cJSON *content);
static void d_book_func(cJSON *content_obj);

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

/**
 * @brief 查询当前会话是否允许发送上行音频。
 *
 * @return true 表示云端会话已就绪，false 表示尚未就绪。
 */
bool ai_session_is_chat_ready(void)
{
    /* 返回当前上行可用状态。 */
    return s_chat_ready;
}

/**
 * @brief 清除会话的上行可用标志。
 *
 * @return 无返回值。
 */
void ai_session_clear_ready(void)
{
    /* 标记上行不可用。 */
    s_chat_ready = false;
}

/**
 * @brief 清空 WS 文本帧累积缓冲与错位计数。
 *
 * @note 收到新连接或链路断开时调用，避免半条 JSON 残留把重连后的第一条消息拼坏。
 *
 * @return 无返回值。
 */
void ai_session_reset_frame_buffer(void)
{
    /* 丢弃残留的文本数据。 */
    s_text_data_len = 0;
    /* 重置错位计数。 */
    s_misalign_events = 0;
}

/**
 * @brief 开始新的对话轮次，重新接收下行数据并解除打断静音。
 *
 * @note 上行可用标志是连接级状态，本函数不清除它。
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
 * @brief 设置云端退出标志状态。
 *
 * @param[in] exited true 表示丢弃会话尾随数据，false 表示允许处理下行数据。
 * @return 无返回值。
 */
void ai_session_set_chat_exited(bool exited)
{
    /* 更新云端退出标志。 */
    s_chat_exited = exited;
}

/**
 * @brief 设置打断静音标志状态，丢弃被中断轮次迟到的云音频与字幕。
 *
 * @param[in] muted true 表示丢弃被中断轮次迟到的云音频与字幕，false 表示允许送入播放器。
 * @return 无返回值。
 */
void ai_session_set_interrupt_muted(bool muted)
{
    /* 更新打断静音标志。 */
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
    /* 首字节小于 0x80 时按单字节 ASCII 处理。 */
    if (c < 0x80)
    {
        return 1;
    }
    /* 首字节高三位为 110 时按双字节字符处理。 */
    if ((c & 0xE0) == 0xC0)
    {
        return 2;
    }
    /* 首字节高四位为 1110 时按三字节字符处理。 */
    if ((c & 0xF0) == 0xE0)
    {
        return 3;
    }
    /* 首字节高五位为 11110 时按四字节字符处理。 */
    if ((c & 0xF8) == 0xF0)
    {
        return 4;
    }
    return 1;
}

/* 当前 UTF-8 字符的续字节是否被字符串结尾截断。 */
static bool asr_char_is_truncated(const unsigned char *p, int clen)
{
    for (int k = 1; k < clen; k++)
    {
        /* 续字节为字符串终止符时说明字符被截断。 */
        if (!p[k])
        {
            return true;
        }
    }
    return false;
}

/* 判断当前字符能否接在唤醒词已匹配位置之后，能则更新偏移与完整匹配计数。 */
static bool asr_try_extend_wakeword(const unsigned char *p,
                                    int clen,
                                    const char *w,
                                    int wlen,
                                    int *wi,
                                    int *full)
{
    /* 首字节不低于 0xE4 且不高于 0xE9 时，才按 CJK 基本区汉字参与匹配。 */
    if (p[0] < 0xE4 || p[0] > 0xE9)
    {
        return true;
    }

    /* 当前匹配偏移加字符长度超过唤醒词长度时判定不匹配。 */
    if (*wi + clen > wlen)
    {
        return false;
    }

    /* 当前文本字符与唤醒词对应字节不一致时判定不匹配。 */
    if (memcmp(p, w + *wi, clen) != 0)
    {
        return false;
    }
    *wi += clen;

    /* 匹配偏移达到唤醒词总长度时记为一次完整匹配。 */
    if (*wi == wlen)
    {
        *wi = 0;
        (*full)++;
    }
    return true;
}

/* 遍历识别文本，统计是否能被重复唤醒词完整覆盖。 */
static bool asr_scan_wakeword_repeats(const char *text, const char *w)
{
    /* 唤醒词总字节数。 */
    int wlen = (int)strlen(w);
    int wi = 0;   /* 当前唤醒词匹配偏移。 */
    int full = 0; /* 已完整匹配的唤醒词数量。 */
    /* 当前 UTF-8 扫描位置。 */
    const unsigned char *p = (const unsigned char *)text;

    while (*p)
    {
        /* 当前字符的字节数。 */
        int clen = utf8_clen(*p);

        /* UTF-8 字符被截断或字符不匹配任一成立时判定不是唤醒词。 */
        if (asr_char_is_truncated(p, clen) ||
            !asr_try_extend_wakeword(p, clen, w, wlen, &wi, &full))
        {
            return false;
        }

        p += clen;
    }

    /* 确认至少完整匹配一次且无残缺尾段。 */
    return (full >= 1 && wi == 0);
}

/**
 * @brief 判断识别文本是否仅由一个或多个唤醒词组成。
 * @param[in] text 待检查的 UTF-8 识别文本。
 * @return true 表示仅包含完整唤醒词，false 表示输入无效或包含其他内容。
 */
static bool asr_is_wakeword_only(const char *text)
{
    /* 输入文本为空，或配置的唤醒词长度为零时无法匹配。 */
    if (!text || strlen(AI_WAKEUP_WORD) == 0)
    {
        return false;
    }

    return asr_scan_wakeword_repeats(text, AI_WAKEUP_WORD);
}

/* ── EVENT 处理器（contentType=EVENT 下的 content.eventType）───────────── */

/** @brief 接收机器人配置事件。 @param[in] eventData_obj 事件数据，当前未使用。 @return 无返回值。 */
static void e_cfg_func(cJSON *eventData_obj)
{
    /* 接收配置事件，当前无需处理。 */
    (void)eventData_obj;
}

/**
 * @brief 处理配置更新回执，允许上行音频发送。
 * @param[in] eventData_obj 事件数据，当前未使用。
 * @return 无返回值。
 */
static void e_chat_update_func(cJSON *eventData_obj)
{
    /* 允许上行音频发送；本回执不再负责开轮，下行丢弃与打断静音由开轮路径清除。 */
    (void)eventData_obj;
    s_chat_ready = true;
    s_chat_exited = false; /* 回执到达说明连接已恢复，清掉遗留的下行丢弃标志 */
    s_interrupt_muted = false; /* 回执之后不再丢弃云音频 */
    joyinside_log_info(TAG, "chat_ready opened (SERVER_VOICE_CHAT_UPDATED)");
}

/**
 * @brief 接收智能体启动事件并解除打断静音。
 * @param[in] eventData_obj 事件数据，当前未使用。
 * @return 无返回值。
 */
static void e_agent_start_func(cJSON *eventData_obj)
{
    /* 智能体启动表示新一轮开始，清除打断静音标志以接收本轮云音频。 */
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
    /* 云端已退出时丢弃当前迟到消息。 */
    if (s_chat_exited)
    {
        return; /* 会话已结束，丢弃告别字幕 */
    }
    /* 用户唤醒打断后丢弃被中断轮次迟到的字幕，与音频使用同一套丢弃条件。 */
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
    /* 云端已退出时丢弃当前迟到消息。 */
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

/**
 * @brief 处理对话轮次完成并尝试恢复有声书。
 * @param[in] eventData_obj 事件数据，当前未使用。
 * @return 无返回值。
 */
static void e_complete_func(cJSON *eventData_obj)
{
    /* 忽略已结束会话，否则在轮次完成后恢复有声书。 */
    (void)eventData_obj;
    /* 云端已退出时丢弃当前迟到消息。 */
    if (s_chat_exited)
    {
        return; /* 会话已结束，跳过恢复和本轮结束 */
    }
    joyinside_log_info(TAG, "COMPLETE: dialog round finished");
    ai_book_resume();
}

/** @brief 记录智能体轮次被打断事件。 @param[in] eventData_obj 事件数据，当前未使用。 @return 无返回值。 */
static void e_interrupted_func(cJSON *eventData_obj)
{
    /* 轮次被打断时保留连接级的上行可用标志。 */
    (void)eventData_obj;
    joyinside_log_info(TAG, "CALL_AGENT_INTERRUPTED (round-level; chat_ready left open)");
}

/**
 * @brief 处理云端打断并重置上一轮播放。
 * @param[in] eventData_obj 事件数据，当前未使用。
 * @return 无返回值。
 */
static void e_interrupt_func(cJSON *eventData_obj)
{
    /* 会话仍有效时清理上一轮播放。 */
    (void)eventData_obj;
    /* 云端已退出时丢弃当前迟到消息。 */
    if (s_chat_exited)
    {
        return; /* 会话已结束，无需清理上一轮播放 */
    }
    joyinside_log_info(TAG, "INTERRUPT: reset previous round playback");
    drv_us673_play_reset();
    drv_us673_play_end();
}

/**
 * @brief 处理云端会话退出并结束本地会话。
 * @param[in] eventData_obj 事件数据，当前未使用。
 * @return 无返回值。
 */
static void e_chat_exit_func(cJSON *eventData_obj)
{
    /* 已由静默超时或其他结束路径处理过时，丢弃迟到的云端退出事件，避免重复播放退出提示。 */
    if (s_chat_exited)
    {
        return;
    }

    /* 丢弃后续下行数据，并通过统一入口结束会话。 */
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
    joyinside_log_debug(TAG,
                        "TTS audioBase64 len=%d (inline path unused).",
                        (int)strlen(audioBase64->valuestring));
}

/* 最终识别文本按唤醒词打断或正常指令分流。 */
static void asr_handle_final(const char *text)
{
    joyinside_log_debug(TAG, "ASR IS_FINAL");

    /* 设备处于单轮模式，且识别文本仅含唤醒词时仅发送打断。 */
    if (!drv_us673_is_multi_dialogue() && asr_is_wakeword_only(text))
    {
        joyinside_log_info(TAG, "single-turn: ASR is wake-word only, pure barge-in, no reply");
        ai_outbound_send_interrupt();
        return;
    }

    /* 正常最终文本播放确认音。 */
    drv_us673_play_prompt("s.mp3");

    /* 设备处于单轮模式时阻塞后续上行音频。 */
    if (!drv_us673_is_multi_dialogue())
    {
        drv_us673_uplink_block_begin();
    }
}

/* 取出 ASR 文本阶段与识别文本，任一缺失时返回 false。 */
static bool asr_pick_fields(cJSON *content_obj, cJSON **type_obj, cJSON **text_obj)
{
    *type_obj = cJSON_GetObjectItem(content_obj, "textType");

    /* 文本阶段节点不存在、节点不是字符串，或字符串指针为空时丢弃 ASR。 */
    if (!*type_obj || !cJSON_IsString(*type_obj) || !(*type_obj)->valuestring)
    {
        joyinside_log_err(TAG, "ASR without textType.");
        return false;
    }

    *text_obj = cJSON_GetObjectItem(content_obj, "text");

    /* 文本节点不存在、节点不是字符串、字符串指针为空，或字符串长度为零时丢弃 ASR。 */
    if (!*text_obj || !cJSON_IsString(*text_obj) || !(*text_obj)->valuestring ||
        strlen((*text_obj)->valuestring) == 0)
    {
        joyinside_log_warn(TAG, "ASR text empty.");
        return false;
    }
    return true;
}

/* 处理并转发 ASR 文本，最终文本再按唤醒词打断或正常指令分流。 */
static void d_asr_func(cJSON *content_obj)
{
    /* 会话已结束：丢弃迟到 ASR，也不刷新静默窗口。 */
    if (s_chat_exited)
    {
        return;
    }
    ai_chat_timer_tick();

    /* 内容对象为空时无法解析消息，直接丢弃。 */
    if (!content_obj)
    {
        joyinside_log_err(TAG, "ASR without content obj, drop.");
        return;
    }

    /* 第 1 步：取出文本阶段与识别文本。 */
    cJSON *textType_obj = NULL;
    cJSON *text_obj = NULL;
    if (!asr_pick_fields(content_obj, &textType_obj, &text_obj))
    {
        return;
    }
    /* 第 2 步：记录并向模组屏幕转发识别文本。 */
    joyinside_log_info(TAG, "ASR(%d): %s", (int)strlen(text_obj->valuestring), text_obj->valuestring);
    ai_dialogue_forward_asr(text_obj->valuestring, (int)strlen(text_obj->valuestring));

    /* 第 3 步：文本阶段与 IS_FINAL 前缀匹配时按最终识别结果处理。 */
    if (strncmp(textType_obj->valuestring, "IS_FINAL", strlen(textType_obj->valuestring)) == 0)
    {
        asr_handle_final(text_obj->valuestring);
    }
    /* 正常最终文本：先落 X 终点打点，再播放确认音并按模式阻塞上行。 */
    /* 本轮语音时长（毫秒）：vadEndTime/vadStartTime 为云端音频流时间轴上的
    绝对秒值，零点为连接建立，故取差值消零点；字段缺失或非法时传负值，
    X 打 invalid。 */
    int32_t speech_ms = -1;
    cJSON *vad_start_obj = cJSON_GetObjectItem(content_obj, "vadStartTime");
    cJSON *vad_end_obj = cJSON_GetObjectItem(content_obj, "vadEndTime");
    if (cJSON_IsNumber(vad_start_obj) && cJSON_IsNumber(vad_end_obj) &&
        vad_end_obj->valuedouble >= vad_start_obj->valuedouble && vad_start_obj->valuedouble >= 0)
    {
        speech_ms = (int32_t)((vad_end_obj->valuedouble - vad_start_obj->valuedouble) * 1000);
    }
    ai_latency_on_asr_final(speech_ms);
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
    /* 有效总时长秒数，缺字段或非正数时按 0 处理。 */
    int duration_s = cJSON_IsNumber(duration_obj) && duration_obj->valueint > 0 ? duration_obj->valueint : 0;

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

/* 按内容类型查表分派消息内容。 */
static void session_dispatch_content(const char *content_type, cJSON *content_obj)
{
    /* i 表示当前检查的顶层内容映射表索引。 */
    for (int i = 0; i < sizeof(content_process_table) / sizeof(process_table_t); i++)
    {
        /* 收到的内容类型与当前表项名称一致时调用对应处理器。 */
        if (strcmp(content_process_table[i].name, content_type) == 0)
        {
            content_process_table[i].func(content_obj);
            break;
        }
    }
}

/* 校验并分派云端 JSON 消息，最后由本函数释放根对象。 */
static void cloud_recv_process(cJSON *root)
{
    /* 状态码节点不存在或不是数字时无法确认响应成功，终止分派。 */
    cJSON *code = cJSON_GetObjectItem(root, "code");
    if (!code || !cJSON_IsNumber(code))
    {
        joyinside_log_debug(TAG, "no code field.");
        cJSON_Delete(root);
        return;
    }

    /* 状态码数值不是 200 时按云端失败响应终止分派。 */
    if (code->valueint != 200)
    {
        joyinside_log_debug(TAG, "code != 200: %d", code->valueint);
        cJSON_Delete(root);
        return;
    }

    /* 内容类型节点不存在、不是字符串或字符串为空时终止分派。 */
    cJSON *content_type_obj = cJSON_GetObjectItem(root, "contentType");
    if (!content_type_obj || !cJSON_IsString(content_type_obj) || content_type_obj->valuestring == NULL)
    {
        joyinside_log_err(TAG, "no contentType, drop.");
        cJSON_Delete(root);
        return;
    }

    /* 按内容类型分派消息，再释放根对象。 */
    session_dispatch_content(content_type_obj->valuestring, cJSON_GetObjectItem(root, "content"));
    cJSON_Delete(root);
}

/**
 * @brief 判断消息是否为有声书保活确认。
 * @param[in] root JSON 根对象。
 * @return true 表示保活确认，否则返回 false。
 */
static bool is_audio_book_pang(const cJSON *root)
{
    /* 判断消息是否为有声书心跳确认。 */
    const cJSON *content_type = cJSON_GetObjectItem(root, "contentType"); /* 顶层内容类型节点。 */
    const cJSON *content = cJSON_GetObjectItem(root, "content"); /* 顶层内容节点。 */
    const cJSON *event_type = cJSON_GetObjectItem(content, "eventType"); /* 内容中的事件类型节点。 */

    return cJSON_IsString(content_type) && content_type->valuestring &&
           strcmp(content_type->valuestring, T_BOOK) == 0 && cJSON_IsString(event_type) &&
           event_type->valuestring && strcmp(event_type->valuestring, ET_B_PANG) == 0;
}

/* ── WS DATA 帧入口 ────────────────────────────────────────────────────── */

/* 校验文本帧并追加到累积缓冲区，成功返回 true。 */
static bool ws_text_append(const esp_websocket_event_data_t *data)
{
    /* 文本累积缓冲区尚未分配时丢弃文本帧。 */
    if (!s_text_data)
    {
        joyinside_log_err(TAG, "TEXT frame before ai_session_init, drop.");
        return false;
    }

    /* 完整消息声明长度超过缓冲上限时丢弃文本帧。 */
    if (data->payload_len > WS_FRAME_MAX)
    {
        joyinside_log_warn(TAG, "WS text frame too large (%d > %d), drop.", data->payload_len, WS_FRAME_MAX);
        return false;
    }

    /* 当前帧长度与已累积长度之和达到缓冲上限时清空累积数据。 */
    if ((data->data_len + s_text_data_len) >= WS_FRAME_MAX)
    {
        joyinside_log_warn(TAG, "recv json too large, drop accumulated data.");
        s_text_data_len = 0;
        return false;
    }

    /* 追加 TEXT 数据并保持字符串终止；续帧操作码不会进入此函数。 */
    memcpy(s_text_data + s_text_data_len, data->data_ptr, data->data_len);
    s_text_data_len += data->data_len;
    s_text_data[s_text_data_len] = '\0';
    return true;
}

/* 除每秒有声书心跳外，把本条消息原文打到日志。 */
static void ws_text_dump_frame(cJSON *root_obj, char *parse_ptr)
{
    /* 解析边界处暂存的原字符，打完日志要还原。 */
    char saved = *parse_ptr;

    *parse_ptr = '\0';
    if (!is_audio_book_pang(root_obj))
    {
        joyinside_json_dump(TAG, s_text_data);
    }
    *parse_ptr = saved;
}

/* 解析并分派缓冲区里的一条完整 JSON，返回 true 表示还能继续解析。 */
static bool ws_text_parse_step(void)
{
    /* 当前 JSON 解析结束位置。 */
    char *parse_ptr = NULL;

    /* 当前解析出的根对象。 */
    cJSON *root_obj = cJSON_ParseWithOpts((const char *)s_text_data, (const char **)&parse_ptr, 1);

    /* 本轮未解析出完整 JSON 时保留或清理累积数据并等待后续帧。 */
    if (!root_obj)
    {
        /* 未解析出完整 JSON 且缓冲已满时清空累积数据。 */
        if (s_text_data_len == WS_FRAME_MAX)
        {
            s_text_data_len = 0;
        }
        joyinside_log_debug(TAG, "accumulated buffer not yet a complete json.");
        return false;
    }

    ws_text_dump_frame(root_obj, parse_ptr);
    cloud_recv_process(root_obj);
    s_text_data_len -= (int)(parse_ptr - s_text_data);

    /* 分派后没有剩余文本时结束解析循环。 */
    if (s_text_data_len <= 0)
    {
        return false;
    }

    /* 分派后仍有未消费文本时将其移至缓冲区起始位置。 */
    memmove(s_text_data, parse_ptr, s_text_data_len);
    return true;
}

/* 判断文本帧首块（跳过前导空白）是否是一个 JSON 对象；0 字节块和纯空白块按正常处理。 */
static bool is_json_object_start(const esp_websocket_event_data_t *data)
{
    /* 本块数据的首字节。 */
    const char *p = (const char *)data->data_ptr;
    /* 本块还可检查的字节数。 */
    int remain = data->data_len;

    /* 0 字节块没有内容可判断。 */
    if (remain <= 0)
    {
        return true;
    }
    /* 跳过前导空白，避免服务端排版差异造成误判。 */
    while (remain > 0 && (*p == ' ' || *p == '\r' || *p == '\n' || *p == '\t'))
    {
        p++;
        remain--;
    }
    /* 整块都是空白时无法判断，按正常处理。 */
    if (remain == 0)
    {
        return true;
    }
    return *p == '{';
}

/**
 * @brief 检查连续异常文本帧，达到阈值时清空缓冲并丢弃整帧。
 * @param data 当前 WS 文本数据块，包含帧内偏移和本块内容。
 * @return true 表示丢弃当前块，false 表示交给文本解析流程。
 */
static bool is_text_frame_broken(const esp_websocket_event_data_t *data)
{
    /* 续块不代表新帧，零字节事件没有内容；两者沿用本帧判定且不改变计数。 */
    if (data->payload_offset != 0 || data->data_len <= 0)
    {
        return s_misalign_events >= AI_SESSION_MISALIGN_ABORT;
    }
    /* 合法首块结束连续异常，恢复正常解析。 */
    if (is_json_object_start(data))
    {
        s_misalign_events = 0;
        return false;
    }
    /* 仅在未达到阈值时累加，达到后保持以丢弃该坏帧的全部续块。 */
    if (s_misalign_events < AI_SESSION_MISALIGN_ABORT)
    {
        s_misalign_events++;
    }
    /* 连续多次才判定错位，单次异常仍按原流程尝试解析。 */
    if (s_misalign_events < AI_SESSION_MISALIGN_ABORT)
    {
        return false;
    }
    s_text_data_len = 0;
    joyinside_log_err(TAG, "WS text frame misaligned %d times, drop accumulated data",
                      AI_SESSION_MISALIGN_ABORT);
    return true;
}

/* 累积并解析 WebSocket 文本数据。 */
static void ws_handle_text(const esp_websocket_event_data_t *data)
{
    /* 缓冲区未分配、帧过大或累积溢出时整帧丢弃。 */
    if (!ws_text_append(data))
    {
        return;
    }

    /* 循环解析缓冲区里的完整 JSON，直到解析不出为止。 */
    while (ws_text_parse_step())
    {
    }
}

/** @brief 将 WebSocket 二进制音频分块送入播放器。 @param[in] data WebSocket 二进制帧。 @return 无返回值。 */
static void ws_handle_binary(const esp_websocket_event_data_t *data)
{
    /* 过滤会话结束后的迟到音频。 */
    /* 云端已退出时丢弃当前迟到消息。 */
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

    /* 首包二进制音频落 Y 终点打点；后续帧由打点模块去重。 */
    ai_latency_on_tts_first_bin();

    const uint8_t *p = (const uint8_t *)data->data_ptr; /* 当前待发送音频位置。 */
    int remaining = data->data_len; /* 尚未送入播放器的字节数。 */
    while (remaining > 0)
    {
        /* 本次发送字节数。 */
        int chunk = remaining > DRV_US673_FEED_MAX_LEN ? DRV_US673_FEED_MAX_LEN : remaining;
        drv_us673_play_feed(p, chunk);
        p += chunk;
        remaining -= chunk;
    }
    /* 二进制帧含有效音频字节时通知有声书已有 TTS 音频。 */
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
        /* 帧错位时丢弃已累积的垃圾数据，不再继续当报文解析。 */
        if (is_text_frame_broken(data))
        {
            break;
        }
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

/** @brief 初始化会话标志及文本累积缓冲区。 @return ESP_OK 表示成功，ESP_ERR_NO_MEM 表示分配失败。 */
esp_err_t ai_session_init(void)
{
    /* 重置会话标志和接收长度。 */
    s_chat_ready = false;
    s_chat_exited = false;
    s_interrupt_muted = false;
    s_text_data_len = 0;
    s_misalign_events = 0;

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
