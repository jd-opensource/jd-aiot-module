/* ========================== ai_outbound 框架卡 ==========================
 * 职责：把本端要告诉云端的会话事件组装成 JSON 文本并发到 WebSocket。
 *
 *   来源（入口 2）                                去向（出口 1）
 * ① 会话/对话层 ─► ai_outbound_xxx ─► snprintf 报文 ─► ai_ws_client_send_text ─► 云端
 * ② 有声书模块 ─► book_play / book_stop / book_ping ─────────────┘
 *
 * [前置条件] 会话 MID 已生成（ai_outbound_mid_rotate）；配置更新还要 Flash 里的设备凭据
 * 时序：生成 MID → 建链后发配置更新 → 会话中发打断/播报/有声书事件
 * 文件职责：ai_outbound.c 出站事件报文组装与发送
 * ====================================================================== */

#include "ai_outbound.h"

#include <stdio.h>
#include <string.h>

#include "joyinside_log.h"
#include "esp_random.h"

#include "app_mem.h"
#include "joyinside_time.h"
#include "joyinside_jwt.h"
#include "svc_dev_info.h"
#include "ai_ws_client.h"

/* 出站模块日志标签。 */
static const char *TAG = "ai_outbound";

#define AI_OUTBOUND_JSON_MAX             (4 * 1024)
#define AI_OUTBOUND_MID_LEN              32 /* 16 个随机字节对应的十六进制字符数。 */
/* 文本播报文本的最大字节数，超过直接拒绝。 */
#define AI_OUTBOUND_TTS_TEXT_MAX         4096
/* 文本播报报文中除文本外的固定部分预留字节数。 */
#define AI_OUTBOUND_TTS_JSON_EXTRA       256

/* 当前会话 MID，供配置更新、控制和保活消息使用。 */
static char s_mid[AI_OUTBOUND_MID_LEN + 1];

/* 最近一次配置更新是否缺少 MCP 凭据；缺凭据时云端不提供设备控制能力，需在补齐后补发。 */
static bool s_config_missing_mcp;

/* 一次配置更新报文用到的缓冲区与设备凭据。 */
typedef struct
{
    char *json;                          /* 配置更新报文缓冲区 */
    char *features;                      /* MCP 特性片段缓冲区 */
    char did[64];                        /* 设备唯一标识 */
    char botid[64];                      /* 设备绑定的机器人标识 */
    char dev_token[64];                  /* 设备令牌 */
    char jwt[JOYINSIDE_JWT_BUFFER_SIZE]; /* 按设备凭据生成的鉴权令牌 */
} config_msg_t;

/* 生成当前会话使用的随机十六进制 MID。 */
static void mid_generate(void)
{
    /* 随机字节到十六进制字符的映射表。 */
    static const char hex[] = "0123456789abcdef";

    /* i 表示当前写入的随机字节序号。 */
    for (int i = 0; i < AI_OUTBOUND_MID_LEN / 2; i++)
    {
        /* b 保存本轮生成的低 8 位随机值。 */
        uint8_t b = (uint8_t)(esp_random() & 0xFF);
        s_mid[i * 2]     = hex[b >> 4];
        s_mid[i * 2 + 1] = hex[b & 0x0F];
    }
    s_mid[AI_OUTBOUND_MID_LEN] = '\0';
}

/**
 * @brief 生成新的对话轮次 MID。
 * @return 无返回值。
 */
void ai_outbound_mid_rotate(void)
{
    mid_generate();
}

/**
 * @brief 查询最近一次配置更新是否缺少 MCP 凭据。
 * @return true 表示缺少凭据、需在凭据补齐后补发一次；false 表示已带凭据。
 */
bool ai_outbound_config_missing_mcp(void)
{
    /* 返回最近一次配置更新的凭据完整情况。 */
    return s_config_missing_mcp;
}

/* 分配配置更新报文与特性片段缓冲区，失败时返回 ESP_ERR_NO_MEM。 */
static esp_err_t config_alloc(config_msg_t *msg)
{
    memset(msg, 0, sizeof(*msg));

    /* 配置更新报文缓冲区分配失败时终止发送。 */
    msg->json = (char *)app_mem_alloc_psram(AI_OUTBOUND_JSON_MAX);
    if (!msg->json)
    {
        joyinside_log_err(TAG, "OOM allocating %d B config json", AI_OUTBOUND_JSON_MAX);
        return ESP_ERR_NO_MEM;
    }

    /* 特性字段缓冲区分配失败时释放配置更新报文。 */
    msg->features = (char *)app_mem_alloc_psram(AI_OUTBOUND_JSON_MAX);
    if (!msg->features)
    {
        joyinside_log_err(TAG, "OOM allocating features buf");
        app_mem_free(msg->json);
        msg->json = NULL;
        return ESP_ERR_NO_MEM;
    }

    msg->features[0] = '\0';
    return ESP_OK;
}

/* 释放配置更新报文缓冲区。 */
static void config_free(config_msg_t *msg)
{
    if (msg->features)
    {
        app_mem_free(msg->features);
    }

    if (msg->json)
    {
        app_mem_free(msg->json);
    }
}

/* 按设备凭据拼出 MCP 特性片段，凭据不全时只发音频配置。 */
static void config_build_features(config_msg_t *msg)
{
    /* DID、机器人标识和设备令牌均读取成功且非空，并且 JWT 生成成功时附加 MCP 特性。 */
    if (dev_info_get(KV_DEV_DID, msg->did, sizeof(msg->did)) == ESP_OK && msg->did[0] &&
        dev_info_get(KV_JOYINSIDE_BOTID, msg->botid, sizeof(msg->botid)) == ESP_OK && msg->botid[0] &&
        dev_info_get(KV_JOYINSIDE_DEVICETOKEN, msg->dev_token, sizeof(msg->dev_token)) == ESP_OK &&
        msg->dev_token[0] && joyinside_jwt_hs256(msg->did, msg->dev_token, msg->jwt, sizeof(msg->jwt)) == 0)
    {
        snprintf(msg->features,
                 AI_OUTBOUND_JSON_MAX,
                 ",\"features\":{"
                 "\"mcp\":{"
                 "\"serverInfo\":{"
                 "\"label\":\"jd-iot\","
                 "\"properties\":{\"did\":\"%s\",\"botId\":\"%s\",\"deviceToken\":\"Bearer %s\"}"
                 "}"
                 "}"
                 "}",
                 msg->did,
                 msg->botid,
                 msg->jwt);

        /* 本次配置带上了 MCP 凭据，后续轮次无需再补发。 */
        s_config_missing_mcp = false;
        return;
    }

    /* 任一凭据缺失、为空或 JWT 生成失败时仅发送音频配置。 */
    s_config_missing_mcp = true;
    joyinside_log_warn(TAG, "device_token/botid/did not ready; sending audio-only config (no deviceToken)");
}

/* 拼出配置更新报文，返回格式化长度。 */
static int config_build_json(const config_msg_t *msg)
{
    return snprintf(msg->json,
                    AI_OUTBOUND_JSON_MAX,
                    "{"
                    "\"mid\":\"%s\","
                    "\"contentType\":\"EVENT\","
                    "\"content\":{"
                    "\"eventType\":\"CLIENT_VOICE_CHAT_UPDATE\","
                    "\"eventData\":{"
                    "\"audio\":{"
                    "\"binary\":true,"
                    "\"output\":{\"codec\":\"mp3\",\"frameSizeMs\":\"20\",\"sampleRate\":\"16000\","
                    "\"stream\":true},"
                    "\"input\":{\"codec\":\"opus\",\"sampleRate\":\"16000\"}"
                    "}"
                    "%s"
                    "}"
                    "}"
                    "}",
                    s_mid,
                    msg->features);
}

/* 发送配置更新报文，格式化成功且未截断时才算成功。 */
static esp_err_t config_send_json(const config_msg_t *msg, int len)
{
    /* 格式化失败或报文被截断时保留失败结果。 */
    if (len <= 0 || len >= AI_OUTBOUND_JSON_MAX)
    {
        joyinside_log_err(TAG, "config json truncated (len=%d)", len);
        return ESP_FAIL;
    }

    /* WebSocket 发送失败时记录错误。 */
    esp_err_t err = ai_ws_client_send_text(msg->json, len);
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "CLIENT_VOICE_CHAT_UPDATE send failed: %s", esp_err_to_name(err));
        return err;
    }

    /* WebSocket 发送成功时记录本条配置更新使用的 MID。 */
    joyinside_log_info(TAG, "CLIENT_VOICE_CHAT_UPDATE sent: mid=%s", s_mid);
    return err;
}

/**
 * @brief 发送语音对话配置更新事件。
 * @return 成功返回 ESP_OK；失败返回内存、发送或格式错误码。
 */
esp_err_t ai_outbound_config_send(void)
{
    /* 配置更新报文与特性片段。 */
    config_msg_t msg;

    /* 第 1 步：分配报文缓冲区。 */
    esp_err_t err = config_alloc(&msg);

    /* 缓冲区分配失败时直接返回内存错误。 */
    if (err != ESP_OK)
    {
        return err;
    }

    /* 第 2 步：拼出 MCP 特性片段与整条报文。 */
    config_build_features(&msg);
    int len = config_build_json(&msg);
    app_mem_free(msg.features);
    msg.features = NULL;

    /* 第 3 步：发送报文。 */
    err = config_send_json(&msg, len);

    /* 收尾：释放报文缓冲区。 */
    config_free(&msg);
    return err;
}

/* 尽力发送音频结束事件，发送失败只告警。 */
static void interrupt_send_audio_finish(void)
{
    /* finish 保存音频结束事件报文。 */
    char finish[128];

    /* flen 记录音频结束事件的格式化长度。 */
    int flen = snprintf(finish,
                        sizeof(finish),
                        "{\"mid\":\"%s\",\"contentType\":\"EVENT\","
                        "\"content\":{\"eventType\":\"CLIENT_AUDIO_FINISH\"}}",
                        s_mid);

    /* 音频结束报文格式化成功且未截断时尽力发送。 */
    if (flen <= 0 || flen >= (int)sizeof(finish))
    {
        return;
    }

    esp_err_t ferr = ai_ws_client_send_text(finish, flen);

    /* 音频结束事件发送失败时仅记录告警，不阻止打断。 */
    if (ferr != ESP_OK)
    {
        joyinside_log_warn(TAG, "CLIENT_AUDIO_FINISH send failed: %s", esp_err_to_name(ferr));
    }
}

/**
 * @brief 通知云端结束音频并打断当前会话。
 * @return 返回打断事件的发送结果。
 */
esp_err_t ai_outbound_send_interrupt(void)
{
    /* 第 1 步：尽力发送音频结束事件。 */
    interrupt_send_audio_finish();

    /* 第 2 步：拼出会话打断事件报文。 */
    char json[128];
    int len = snprintf(json,
                       sizeof(json),
                       "{\"mid\":\"%s\",\"contentType\":\"EVENT\","
                       "\"content\":{\"eventType\":\"CLIENT_INTERRUPT\"}}",
                       s_mid);

    /* 格式化失败或报文达到缓冲区容量时返回失败。 */
    if (len <= 0 || len >= (int)sizeof(json))
    {
        joyinside_log_err(TAG, "interrupt json truncated (len=%d)", len);
        return ESP_FAIL;
    }

    /* 第 3 步：发送会话打断事件。 */
    esp_err_t err = ai_ws_client_send_text(json, len);

    /* 会话打断事件发送失败时记录告警。 */
    if (err != ESP_OK)
    {
        joyinside_log_warn(TAG, "CLIENT_INTERRUPT send failed: %s", esp_err_to_name(err));
    }
    return err;
}

/* 校验文本播报请求，成功时通过 text_len 返回文本字节数。 */
static esp_err_t tts_check_request(const char *text, size_t *text_len)
{
    /* 文本指针为空时拒绝请求。 */
    if (!text)
    {
        return ESP_ERR_INVALID_ARG;
    }

    /* 当前会话 MID 为空时无法关联播报请求。 */
    if (s_mid[0] == '\0')
    {
        joyinside_log_warn(TAG, "text_to_speech with no session mid, drop");
        return ESP_ERR_INVALID_STATE;
    }

    *text_len = strlen(text);

    /* 文本超过上限时拒绝请求。 */
    if (*text_len > AI_OUTBOUND_TTS_TEXT_MAX)
    {
        joyinside_log_warn(TAG, "text_to_speech too long (%u B), drop", (unsigned)*text_len);
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

/* 拼出文本播报事件报文，返回格式化长度。 */
static int tts_format_json(char *json, size_t cap, const char *text)
{
    return snprintf(json,
                    cap,
                    "{\"mid\":\"%s\",\"contentType\":\"EVENT\","
                    "\"content\":{\"eventType\":\"CLIENT_INPUT_TEXT_TO_SPEECH\","
                    "\"eventData\":{\"text\":\"%s\"}}}",
                    s_mid,
                    text);
}

/* 按文本长度分配报文缓冲区，拼出并发送文本播报事件。 */
static esp_err_t tts_send_json(const char *text, size_t text_len)
{
    /* 按文本长度分配播报报文缓冲区。 */
    size_t cap = AI_OUTBOUND_TTS_JSON_EXTRA + text_len;
    char *json = (char *)app_mem_alloc_psram(cap);

    /* 文本播报报文缓冲区分配失败时终止发送。 */
    if (!json)
    {
        joyinside_log_err(TAG, "OOM allocating %u B text-to-speech json", (unsigned)cap);
        return ESP_ERR_NO_MEM;
    }

    /* 拼出文本播报事件报文。 */
    int len = tts_format_json(json, cap, text);

    /* 格式化成功且未截断时发送，否则保留失败结果。 */
    esp_err_t err = ESP_FAIL;
    if (len > 0 && len < (int)cap)
    {
        err = ai_ws_client_send_text(json, len);

        /* 文本播报事件发送失败时记录告警。 */
        if (err != ESP_OK)
        {
            joyinside_log_warn(TAG, "CLIENT_INPUT_TEXT_TO_SPEECH send failed: %s", esp_err_to_name(err));
        }
    }
    else
    {
        joyinside_log_err(TAG, "text-to-speech json truncated (len=%d)", len);
    }

    /* 收尾：释放报文缓冲区。 */
    app_mem_free(json);
    return err;
}

/**
 * @brief 请求云端在当前会话中合成并播报文本。
 * @param[in] text 待合成的 NUL 结尾 UTF-8 文本。
 * @return 成功返回 ESP_OK；失败返回参数、状态、内存、发送或格式错误码。
 */
esp_err_t ai_outbound_text_to_speech(const char *text)
{
    /* text_len 保存待播报文本的字节数。 */
    size_t text_len = 0;

    /* 请求参数、会话状态或长度不合法时直接返回。 */
    esp_err_t err = tts_check_request(text, &text_len);
    if (err != ESP_OK)
    {
        return err;
    }

    /* 拼出并发送文本播报事件。 */
    return tts_send_json(text, text_len);
}

/* 拼出章节播放事件报文，返回格式化长度。 */
static int book_format_play(char *json, size_t cap, const char *book_id, const char *chapter_id, uint64_t ts)
{
    return snprintf(json,
                    cap,
                    "{\"mid\":\"%s\",\"t\":%llu,\"contentType\":\"AUDIO_BOOK\","
                    "\"content\":{\"eventType\":\"AUDIO_BOOK_PLAY\","
                    "\"eventData\":{\"bookId\":\"%s\",\"chapterId\":\"%s\"}}}",
                    s_mid,
                    (unsigned long long)ts,
                    book_id,
                    chapter_id);
}

/**
 * @brief 上报有声书章节开始播放。
 * @param[in] book_id 书籍标识。
 * @param[in] chapter_id 章节标识。
 * @return 成功返回 ESP_OK；失败返回参数、状态、发送或格式错误码。
 */
esp_err_t ai_outbound_book_play(const char *book_id, const char *chapter_id)
{
    /* 书籍标识或章节标识为空时拒绝上报。 */
    if (!book_id || !chapter_id)
    {
        return ESP_ERR_INVALID_ARG;
    }

    /* 当前会话 MID 为空时无法关联播放事件。 */
    if (s_mid[0] == '\0')
    {
        joyinside_log_warn(TAG, "book_play with no session mid, drop");
        return ESP_ERR_INVALID_STATE;
    }

    /* 第 1 步：拼出章节播放事件报文。 */
    char json[320];
    int len = book_format_play(json, sizeof(json), book_id, chapter_id, joyinside_get_timestamp_ms());

    /* 格式化失败或报文达到缓冲区容量时返回失败。 */
    if (len <= 0 || len >= (int)sizeof(json))
    {
        joyinside_log_err(TAG, "book_play json truncated (len=%d)", len);
        return ESP_FAIL;
    }

    /* 第 2 步：发送章节播放事件。 */
    esp_err_t err = ai_ws_client_send_text(json, len);

    /* 章节播放事件发送失败时记录告警。 */
    if (err != ESP_OK)
    {
        joyinside_log_warn(TAG, "AUDIO_BOOK_PLAY send failed: %s", esp_err_to_name(err));
    }
    return err;
}

/* 拼出章节停止事件报文，返回格式化长度。 */
static int book_format_stop(char *json, size_t cap, const char *book_id, const char *chapter_id, int progress,
                            bool finish, uint64_t ts)
{
    return snprintf(json,
                    cap,
                    "{\"mid\":\"%s\",\"t\":%llu,\"contentType\":\"AUDIO_BOOK\","
                    "\"content\":{\"eventType\":\"AUDIO_BOOK_STOP\","
                    "\"eventData\":{\"bookId\":\"%s\",\"chapterId\":\"%s\",\"progress\":%d,\"finish\":%s}}}",
                    s_mid,
                    (unsigned long long)ts,
                    book_id,
                    chapter_id,
                    progress,
                    finish ? "true" : "false");
}

/* 拼出并发送章节停止事件，返回发送结果。 */
static esp_err_t book_send_stop(const char *book_id, const char *chapter_id, int progress, bool finish)
{
    /* 拼出章节停止事件报文。 */
    char json[360];
    int len = book_format_stop(json,
                               sizeof(json),
                               book_id,
                               chapter_id,
                               progress,
                               finish,
                               joyinside_get_timestamp_ms());

    /* 格式化失败或报文达到缓冲区容量时返回失败。 */
    if (len <= 0 || len >= (int)sizeof(json))
    {
        joyinside_log_err(TAG, "book_stop json truncated (len=%d)", len);
        return ESP_FAIL;
    }

    /* 章节停止事件发送失败时记录告警。 */
    esp_err_t err = ai_ws_client_send_text(json, len);
    if (err != ESP_OK)
    {
        joyinside_log_warn(TAG, "AUDIO_BOOK_STOP send failed: %s", esp_err_to_name(err));
    }
    return err;
}

/**
 * @brief 上报有声书章节停止播放及进度。
 * @param[in] book_id 书籍标识。
 * @param[in] chapter_id 章节标识。
 * @param[in] progress 已播放秒数。
 * @param[in] finish 是否自然播放完毕。
 * @return 成功返回 ESP_OK；失败返回参数、状态、发送或格式错误码。
 */
esp_err_t ai_outbound_book_stop(const char *book_id, const char *chapter_id, int progress, bool finish)
{
    /* 书籍标识或章节标识为空时拒绝上报。 */
    if (!book_id || !chapter_id)
    {
        return ESP_ERR_INVALID_ARG;
    }

    /* 当前会话 MID 为空时无法关联停止事件。 */
    if (s_mid[0] == '\0')
    {
        joyinside_log_warn(TAG, "book_stop with no session mid, drop");
        return ESP_ERR_INVALID_STATE;
    }

    /* 拼出并发送章节停止事件。 */
    return book_send_stop(book_id, chapter_id, progress, finish);
}

/**
 * @brief 发送一次有声书会话保活事件。
 * @return 成功返回 ESP_OK；失败返回状态、发送或格式错误码。
 */
esp_err_t ai_outbound_book_ping(void)
{
    /* 当前会话 MID 为空时无法发送保活事件。 */
    if (s_mid[0] == '\0')
    {
        return ESP_ERR_INVALID_STATE;
    }

    /* 第 1 步：拼出有声书保活事件报文。 */
    char json[256];
    int len = snprintf(json,
                       sizeof(json),
                       "{\"mid\":\"%s\",\"t\":%llu,\"contentType\":\"AUDIO_BOOK\","
                       "\"content\":{\"eventType\":\"AUDIO_BOOK_PING\",\"eventData\":{}}}",
                       s_mid,
                       (unsigned long long)joyinside_get_timestamp_ms());

    /* 格式化失败或报文达到缓冲区容量时返回失败。 */
    if (len <= 0 || len >= (int)sizeof(json))
    {
        return ESP_FAIL;
    }

    /* 第 2 步：发送保活事件。 */
    return ai_ws_client_send_text(json, len);
}
