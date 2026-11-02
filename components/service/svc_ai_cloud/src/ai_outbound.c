/*
 * ai_outbound.c — AI 对话会话出站消息，接口见 ai_outbound.h。
 */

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

#define AI_OUTBOUND_JSON_MAX   (4 * 1024)
#define AI_OUTBOUND_MID_LEN    32          /* 16 个随机字节对应的十六进制字符数。 */

/* 当前会话 MID，供配置更新、控制和保活消息使用。 */
static char s_mid[AI_OUTBOUND_MID_LEN + 1];

/* 最近一次配置更新是否缺少 MCP 凭据；缺凭据时云端不提供设备控制能力，需在补齐后补发。 */
static bool s_config_missing_mcp;

/**
 * @brief 生成当前会话使用的随机十六进制 MID。
 *
 * @param 无。
 * @return 无。
 */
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
 *
 * @param 无。
 * @return 无返回值。
 */
void ai_outbound_mid_rotate(void)
{
    mid_generate();
}

/**
 * @brief 查询最近一次配置更新是否缺少 MCP 凭据。
 *
 * @param 无。
 * @return true 表示缺少凭据、需在凭据补齐后补发一次；false 表示已带凭据。
 */
bool ai_outbound_config_missing_mcp(void)
{
    /* 返回最近一次配置更新的凭据完整情况。 */
    return s_config_missing_mcp;
}

/**
 * @brief 发送语音对话配置更新事件。
 *
 * @param 无。
 * @return 成功返回 ESP_OK；失败返回内存、发送或格式错误码。
 */
esp_err_t ai_outbound_config_send(void)
{
    /* json 保存配置更新报文。 */
    char *json = (char *)app_mem_alloc_psram(AI_OUTBOUND_JSON_MAX);

    /* 配置更新报文缓冲区分配失败时终止发送。 */
    if (!json)
    {
        joyinside_log_err(TAG, "OOM allocating %d B config json", AI_OUTBOUND_JSON_MAX);
        return ESP_ERR_NO_MEM;
    }

    /* did 保存设备唯一标识。 */
    char did[64] =
    {
        0
    };
    /* botid 保存设备绑定的机器人标识。 */
    char botid[64] =
    {
        0
    };
    /* dev_token 保存设备令牌。 */
    char dev_token[64] =
    {
        0
    };
    /* jwt 保存根据设备凭据生成的鉴权令牌。 */
    char jwt[JOYINSIDE_JWT_BUFFER_SIZE] =
    {
        0
    };
    /* features 保存可选的 MCP 特性字段。 */
    char *features = (char *)app_mem_alloc_psram(AI_OUTBOUND_JSON_MAX);

    /* 特性字段缓冲区分配失败时释放配置更新报文。 */
    if (!features)
    {
        joyinside_log_err(TAG, "OOM allocating features buf");
        app_mem_free(json);
        return ESP_ERR_NO_MEM;
    }
    features[0] = '\0';

    /* DID、机器人标识和设备令牌均读取成功且非空，并且 JWT 生成成功时附加 MCP 特性。 */
    if (dev_info_get(KV_DEV_DID, did, sizeof(did)) == ESP_OK && did[0] &&
        dev_info_get(KV_JOYINSIDE_BOTID, botid, sizeof(botid)) == ESP_OK && botid[0] &&
        dev_info_get(KV_JOYINSIDE_DEVICETOKEN, dev_token, sizeof(dev_token)) == ESP_OK && dev_token[0] &&
        joyinside_jwt_hs256(did, dev_token, jwt, sizeof(jwt)) == 0)
    {
        snprintf(features, AI_OUTBOUND_JSON_MAX,
            ",\"features\":{"
                "\"mcp\":{"
                    "\"serverInfo\":{"
                        "\"label\":\"jd-iot\","
                        "\"properties\":{\"did\":\"%s\",\"botId\":\"%s\",\"deviceToken\":\"Bearer %s\"}"
                    "}"
                "}"
            "}",
            did, botid, jwt);
        /* 本次配置带上了 MCP 凭据，后续轮次无需再补发。 */
        s_config_missing_mcp = false;
    }
    /* 任一凭据缺失、为空或 JWT 生成失败时仅发送音频配置。 */
    else
    {
        s_config_missing_mcp = true;
        joyinside_log_warn(TAG, "device_token/botid/did not ready; sending audio-only config (no deviceToken)");
    }

    /* len 记录配置更新报文的格式化长度。 */
    int len = snprintf(json, AI_OUTBOUND_JSON_MAX,
        "{"
            "\"mid\":\"%s\","
            "\"contentType\":\"EVENT\","
            "\"content\":{"
                "\"eventType\":\"CLIENT_VOICE_CHAT_UPDATE\","
                "\"eventData\":{"
                    "\"audio\":{"
                        "\"binary\":true,"
                        "\"output\":{\"codec\":\"mp3\",\"frameSizeMs\":\"20\",\"sampleRate\":\"16000\",\"stream\":true},"
                        "\"input\":{\"codec\":\"opus\",\"sampleRate\":\"16000\"}"
                    "}"
                    "%s"
                "}"
            "}"
        "}",
        s_mid, features);

    app_mem_free(features);

    /* err 保存配置更新事件的最终发送结果。 */
    esp_err_t err = ESP_FAIL;

    /* 格式化长度为正且未达到缓冲区容量时发送完整报文。 */
    if (len > 0 && len < AI_OUTBOUND_JSON_MAX)
    {
        err = ai_ws_client_send_text(json, len);

        /* WebSocket 发送失败时记录错误。 */
        if (err != ESP_OK)
        {
            joyinside_log_err(TAG, "CLIENT_VOICE_CHAT_UPDATE send failed: %s", esp_err_to_name(err));
        }
        /* WebSocket 发送成功时记录本条配置更新使用的 MID。 */
        else
        {
            joyinside_log_info(TAG, "CLIENT_VOICE_CHAT_UPDATE sent: mid=%s", s_mid);
        }
    }
    /* 格式化失败或报文被截断时保留失败结果。 */
    else
    {
        joyinside_log_err(TAG, "config json truncated (len=%d)", len);
    }

    app_mem_free(json);
    return err;
}

/**
 * @brief 通知云端结束音频并打断当前会话。
 *
 * @param 无。
 * @return 返回打断事件的发送结果。
 */
esp_err_t ai_outbound_send_interrupt(void)
{
    /* finish 保存音频结束事件报文。 */
    char finish[128];
    /* flen 记录音频结束事件的格式化长度。 */
    int flen = snprintf(finish, sizeof(finish),
        "{\"mid\":\"%s\",\"contentType\":\"EVENT\","
            "\"content\":{\"eventType\":\"CLIENT_AUDIO_FINISH\"}}",
        s_mid);

    /* 音频结束报文格式化成功且未截断时尽力发送。 */
    if (flen > 0 && flen < (int)sizeof(finish))
    {
        /* ferr 保存音频结束事件的发送结果。 */
        esp_err_t ferr = ai_ws_client_send_text(finish, flen);

        /* 音频结束事件发送失败时仅记录告警，不阻止打断。 */
        if (ferr != ESP_OK)
        {
            joyinside_log_warn(TAG, "CLIENT_AUDIO_FINISH send failed: %s", esp_err_to_name(ferr));
        }
    }

    /* json 保存会话打断事件报文。 */
    char json[128];
    /* len 记录会话打断事件的格式化长度。 */
    int len = snprintf(json, sizeof(json),
        "{\"mid\":\"%s\",\"contentType\":\"EVENT\","
            "\"content\":{\"eventType\":\"CLIENT_INTERRUPT\"}}",
        s_mid);

    /* 格式化失败或报文达到缓冲区容量时返回失败。 */
    if (len <= 0 || len >= (int)sizeof(json))
    {
        joyinside_log_err(TAG, "interrupt json truncated (len=%d)", len);
        return ESP_FAIL;
    }

    /* err 保存会话打断事件的发送结果。 */
    esp_err_t err = ai_ws_client_send_text(json, len);

    /* 会话打断事件发送失败时记录告警。 */
    if (err != ESP_OK)
    {
        joyinside_log_warn(TAG, "CLIENT_INTERRUPT send failed: %s", esp_err_to_name(err));
    }
    return err;
}

/**
 * @brief 请求云端在当前会话中合成并播报文本。
 *
 * @param[in] text 待合成的 NUL 结尾 UTF-8 文本。
 * @return 成功返回 ESP_OK；失败返回参数、状态、内存、发送或格式错误码。
 */
esp_err_t ai_outbound_text_to_speech(const char *text)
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

    /* text_len 保存待播报文本的字节数。 */
    size_t text_len = strlen(text);

    /* 文本超过 4 KB 上限时拒绝请求。 */
    if (text_len > 4096)
    {
        joyinside_log_warn(TAG, "text_to_speech too long (%u B), drop", (unsigned)text_len);
        return ESP_ERR_INVALID_ARG;
    }

    /* cap 保存文本播报报文缓冲区容量。 */
    size_t cap = 256 + text_len;
    /* json 保存文本播报事件报文。 */
    char *json = (char *)app_mem_alloc_psram(cap);

    /* 文本播报报文缓冲区分配失败时终止发送。 */
    if (!json)
    {
        joyinside_log_err(TAG, "OOM allocating %u B text-to-speech json", (unsigned)cap);
        return ESP_ERR_NO_MEM;
    }

    /* len 记录文本播报事件的格式化长度。 */
    int len = snprintf(json, cap,
        "{\"mid\":\"%s\",\"contentType\":\"EVENT\","
            "\"content\":{\"eventType\":\"CLIENT_INPUT_TEXT_TO_SPEECH\","
            "\"eventData\":{\"text\":\"%s\"}}}",
        s_mid, text);
    /* err 保存文本播报事件的最终发送结果。 */
    esp_err_t err = ESP_FAIL;

    /* 格式化长度为正且小于缓冲区容量时发送完整报文。 */
    if (len > 0 && len < (int)cap)
    {
        err = ai_ws_client_send_text(json, len);

        /* 文本播报事件发送失败时记录告警。 */
        if (err != ESP_OK)
        {
            joyinside_log_warn(TAG, "CLIENT_INPUT_TEXT_TO_SPEECH send failed: %s", esp_err_to_name(err));
        }
    }
    /* 格式化失败或报文被截断时保留失败结果。 */
    else
    {
        joyinside_log_err(TAG, "text-to-speech json truncated (len=%d)", len);
    }
    app_mem_free(json);
    return err;
}

/**
 * @brief 上报有声书章节开始播放。
 *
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

    /* ts 保存播放事件的毫秒级纪元时间戳。 */
    uint64_t ts = joyinside_get_timestamp_ms();
    /* json 保存章节播放事件报文。 */
    char json[320];
    /* len 记录章节播放事件的格式化长度。 */
    int len = snprintf(json, sizeof(json),
        "{\"mid\":\"%s\",\"t\":%llu,\"contentType\":\"AUDIO_BOOK\","
            "\"content\":{\"eventType\":\"AUDIO_BOOK_PLAY\","
            "\"eventData\":{\"bookId\":\"%s\",\"chapterId\":\"%s\"}}}",
        s_mid, (unsigned long long)ts, book_id, chapter_id);

    /* 格式化失败或报文达到缓冲区容量时返回失败。 */
    if (len <= 0 || len >= (int)sizeof(json))
    {
        joyinside_log_err(TAG, "book_play json truncated (len=%d)", len);
        return ESP_FAIL;
    }

    /* err 保存章节播放事件的发送结果。 */
    esp_err_t err = ai_ws_client_send_text(json, len);

    /* 章节播放事件发送失败时记录告警。 */
    if (err != ESP_OK)
    {
        joyinside_log_warn(TAG, "AUDIO_BOOK_PLAY send failed: %s", esp_err_to_name(err));
    }
    return err;
}

/**
 * @brief 上报有声书章节停止播放及进度。
 *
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

    /* ts 保存停止事件的毫秒级纪元时间戳。 */
    uint64_t ts = joyinside_get_timestamp_ms();
    /* json 保存章节停止事件报文。 */
    char json[360];
    /* len 记录章节停止事件的格式化长度。 */
    int len = snprintf(json, sizeof(json),
        "{\"mid\":\"%s\",\"t\":%llu,\"contentType\":\"AUDIO_BOOK\","
            "\"content\":{\"eventType\":\"AUDIO_BOOK_STOP\","
            "\"eventData\":{\"bookId\":\"%s\",\"chapterId\":\"%s\",\"progress\":%d,\"finish\":%s}}}",
        s_mid, (unsigned long long)ts, book_id, chapter_id, progress, finish ? "true" : "false");

    /* 格式化失败或报文达到缓冲区容量时返回失败。 */
    if (len <= 0 || len >= (int)sizeof(json))
    {
        joyinside_log_err(TAG, "book_stop json truncated (len=%d)", len);
        return ESP_FAIL;
    }

    /* err 保存章节停止事件的发送结果。 */
    esp_err_t err = ai_ws_client_send_text(json, len);

    /* 章节停止事件发送失败时记录告警。 */
    if (err != ESP_OK)
    {
        joyinside_log_warn(TAG, "AUDIO_BOOK_STOP send failed: %s", esp_err_to_name(err));
    }
    return err;
}

/**
 * @brief 发送一次有声书会话保活事件。
 *
 * @param 无。
 * @return 成功返回 ESP_OK；失败返回状态、发送或格式错误码。
 */
esp_err_t ai_outbound_book_ping(void)
{
    /* 当前会话 MID 为空时无法发送保活事件。 */
    if (s_mid[0] == '\0')
    {
        return ESP_ERR_INVALID_STATE;
    }

    /* ts 保存保活事件的毫秒级纪元时间戳。 */
    uint64_t ts = joyinside_get_timestamp_ms();
    /* json 保存有声书保活事件报文。 */
    char json[256];
    /* len 记录有声书保活事件的格式化长度。 */
    int len = snprintf(json, sizeof(json),
        "{\"mid\":\"%s\",\"t\":%llu,\"contentType\":\"AUDIO_BOOK\","
            "\"content\":{\"eventType\":\"AUDIO_BOOK_PING\",\"eventData\":{}}}",
        s_mid, (unsigned long long)ts);

    /* 格式化失败或报文达到缓冲区容量时返回失败。 */
    if (len <= 0 || len >= (int)sizeof(json))
    {
        return ESP_FAIL;
    }
    return ai_ws_client_send_text(json, len);
}
