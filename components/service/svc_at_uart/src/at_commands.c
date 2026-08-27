#include "at_commands.h"
#include "at_cmd_ids.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "joyinside_log.h"
#include "esp_mac.h"
#include "version.h"

#include "app_event.h"
#include "app_mem.h"
#include "app_system.h"
#include "svc_dev_info.h"
#include "drv_at_uart.h"
#include "drv_us673.h"
#ifdef CONFIG_NEAR_WAKE_ENABLE_DEFAULT
#include "svc_near_wake.h"
#endif

static const char *TAG = "at_cmd";

static at_uart_async_cb_t s_spec_cb;
static void              *s_spec_ctx;
static at_uart_async_cb_t s_ota_cb;
static void              *s_ota_ctx;
static at_uart_async_cb_t s_dialogue_cb;
static void              *s_dialogue_ctx;

void at_commands_set_spec_handler(at_uart_async_cb_t cb, void *ctx)
{
    /* 保存物模型异步回调及上下文。 */
    s_spec_cb = cb;
    s_spec_ctx = ctx;
}

void at_commands_set_ota_handler(at_uart_async_cb_t cb, void *ctx)
{
    /* 保存 OTA 异步回调及上下文。 */
    s_ota_cb = cb;
    s_ota_ctx = ctx;
}

void at_commands_set_dialogue_handler(at_uart_async_cb_t cb, void *ctx)
{
    /* 保存对话异步回调及上下文。 */
    s_dialogue_cb = cb;
    s_dialogue_ctx = ctx;
}

#define AT_STATUS_OK                0x00
#define AT_STATUS_FAIL              0xFF
#define AT_STATUS_BAD_ARG           0x01

#define AT_STR_FIELD_MAX            64      /* Per identity string field cap */
#define AT_TONE_RSP_LEN             32      /* Legacy fixed tone-response size */

/* Big-endian pack/unpack for the identity payload (legacy wire format). */
#define AT_READ_U16_BE(p)  ((uint16_t)((p)[0] << 8 | (p)[1]))
#define AT_READ_U32_BE(p)  ((uint32_t)((uint32_t)(p)[0] << 24 | (uint32_t)(p)[1] << 16 | \
                                      (uint32_t)(p)[2] << 8 | (uint32_t)(p)[3]))
#define AT_PUT_U32_BE(buf, off, val)                       \
    do {                                                   \
        (buf)[(off)++] = (uint8_t)(((val) >> 24) & 0xFF);  \
        (buf)[(off)++] = (uint8_t)(((val) >> 16) & 0xFF);  \
        (buf)[(off)++] = (uint8_t)(((val) >> 8) & 0xFF);   \
        (buf)[(off)++] = (uint8_t)((val) & 0xFF);          \
    } while (0)

static void handle_read_mac(const uint8_t *payload, uint16_t len)
{
    /* 读取蓝牙 MAC 并按文本格式响应。 */
    (void)payload;
    (void)len;
    uint8_t mac[6] = {0};
    esp_err_t err = esp_read_mac(mac, ESP_MAC_BT);
    if (err != ESP_OK) {
        joyinside_log_err(TAG, "Read MAC failed: %s", esp_err_to_name(err));
        return;
    }
    char str[18] = {0};
    int n = snprintf(str, sizeof(str), "%02x:%02x:%02x:%02x:%02x:%02x",
                     mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    drv_at_uart_raw_send(AT_CMD_READ_MAC_RSP, (const uint8_t *)str, (uint16_t)n);
}

static void handle_read_time(const uint8_t *payload, uint16_t len)
{
    /* 读取当前时间并按大端序响应。 */
    (void)payload;
    (void)len;
    time_t now = 0;
    time(&now);
    uint8_t buf[4] = {0};
    uint16_t off = 0;
    AT_PUT_U32_BE(buf, off, (uint32_t)now);
    drv_at_uart_raw_send(AT_CMD_READ_TIME_RSP, buf, off);
}

static void handle_read_version(const uint8_t *payload, uint16_t len)
{
    /* 返回当前固件版本。 */
    (void)payload;
    (void)len;
    const char *ver = FIRM_VERSION;
    drv_at_uart_raw_send(AT_CMD_READ_VERSION_RSP, (const uint8_t *)ver, (uint16_t)strlen(ver));
}

static void handle_read_status(const uint8_t *payload, uint16_t len)
{
    /* 返回当前系统状态。 */
    (void)payload;
    (void)len;
    /* 系统状态 0..5 沿用旧协议映射，0xFF 表示未知。 */
    uint8_t st = (uint8_t)app_system_get_state();
    drv_at_uart_raw_send(AT_CMD_READ_STATUS_RSP, &st, 1);
}

static void handle_read_pid(const uint8_t *payload, uint16_t len)
{
    /* 读取设备身份字段并组装协议响应。 */
    (void)payload;
    (void)len;
    /* 预留身份信息响应缓冲区。 */
    uint8_t *buf = (uint8_t *)app_mem_alloc_psram(AT_STR_FIELD_MAX * 5);
    if (!buf) {
        joyinside_log_err(TAG, "Read PID failed: OOM");
        drv_at_uart_raw_send(AT_CMD_READ_PID_RSP, NULL, 0);
        return;
    }
    memset(buf, 0, AT_STR_FIELD_MAX * 5);
    uint8_t *p = buf;

    /* 编排固定长度的 PID 与 AppID。 */
    int pid = 0;
    dev_info_get(KV_DEV_PID, (char *)&pid, sizeof(pid));
    pid = (int)AT_READ_U32_BE((uint8_t *)&pid);
    memcpy(p, &pid, sizeof(pid));
    p += sizeof(pid);

    char appid_str[32] = {0};
    dev_info_get(KV_JOYINSIDE_APPID, appid_str, sizeof(appid_str));
    int appid = atoi(appid_str);
    appid = (int)AT_READ_U32_BE((uint8_t *)&appid);
    memcpy(p, &appid, sizeof(appid));
    p += sizeof(appid);

    /* 编排带长度前缀的授权及厂商字段。 */
    dev_info_get(KV_JOYINSIDE_AK_ID, (char *)p + 1, AT_STR_FIELD_MAX);
    uint8_t akid_len = (uint8_t)strlen((char *)p + 1);
    *p = akid_len;
    p += akid_len + 1;

    dev_info_get(KV_JOYINSIDE_AK_SECRET, (char *)p + 1, AT_STR_FIELD_MAX);
    uint8_t aksec_len = (uint8_t)strlen((char *)p + 1);
    *p = aksec_len;
    p += aksec_len + 1;

    dev_info_get(KV_JOYINSIDE_VENDORID, (char *)p + 1, AT_STR_FIELD_MAX);
    uint8_t vendor_len = (uint8_t)strlen((char *)p + 1);
    *p = vendor_len;
    p += vendor_len + 1;

    /* 追加功能版本与型号。 */
    uint8_t feature_ver = 0;
    dev_info_get(KV_DEV_FEATURE_VERSION, (char *)&feature_ver, sizeof(feature_ver));
    *p = feature_ver;
    p += 1;

    uint16_t model_id = 0;
    dev_info_get(KV_DEV_MODEL_ID, (char *)&model_id, sizeof(model_id));
    model_id = AT_READ_U16_BE((uint8_t *)&model_id);
    memcpy(p, &model_id, sizeof(model_id));
    p += sizeof(model_id);

    /* 发送有效数据并释放临时缓冲区。 */
    drv_at_uart_raw_send(AT_CMD_READ_PID_RSP, buf, (uint16_t)(p - buf));
    app_mem_free(buf);
}

static void identity_rollback(void)
{
    /* 删除已写入的全部设备身份字段。 */
    dev_info_del(KV_DEV_MODEL_ID);
    dev_info_del(KV_DEV_FEATURE_VERSION);
    dev_info_del(KV_JOYINSIDE_VENDORID);
    dev_info_del(KV_JOYINSIDE_AK_SECRET);
    dev_info_del(KV_JOYINSIDE_AK_ID);
    dev_info_del(KV_JOYINSIDE_APPID);
    dev_info_del(KV_DEV_PID);
}

/* Advance/validate the parse cursor; bail to the fail path on overrun. */
#define AT_NEED(n)                              \
    do {                                        \
        if ((uint32_t)off + (n) > len) {        \
            status = AT_STATUS_FAIL;            \
            goto out;                           \
        }                                       \
    } while (0)

static void handle_write_pid(const uint8_t *payload, uint16_t len)
{
    /* 解析并持久化设备身份信息。 */
    uint8_t status = AT_STATUS_OK;
    char *scratch = NULL;
    uint16_t off = 0;

    /* 先校验载荷并解析固定字段。 */
    if (!payload) {
        status = AT_STATUS_FAIL;
        goto out;
    }

    AT_NEED(4);
    uint32_t pid = AT_READ_U32_BE(&payload[off]);
    off += 4;

    AT_NEED(4);
    uint32_t appid = AT_READ_U32_BE(&payload[off]);
    off += 4;

    /* 分配并划分三个字符串字段的临时缓冲区。 */
    scratch = (char *)app_mem_alloc_psram(AT_STR_FIELD_MAX * 3);
    if (!scratch) {
        joyinside_log_err(TAG, "Write PID failed: OOM");
        status = AT_STATUS_FAIL;
        goto out;
    }
    memset(scratch, 0, AT_STR_FIELD_MAX * 3);
    char *akid = scratch;
    char *aksec = scratch + AT_STR_FIELD_MAX;
    char *vendor = scratch + AT_STR_FIELD_MAX * 2;

    /* 依次解析三个带长度前缀的字符串。 */
    AT_NEED(1);
    uint8_t akid_len = payload[off++];
    if (akid_len >= AT_STR_FIELD_MAX) {
        status = AT_STATUS_FAIL;
        goto out;
    }
    AT_NEED(akid_len);
    memcpy(akid, &payload[off], akid_len);
    off += akid_len;

    AT_NEED(1);
    uint8_t aksec_len = payload[off++];
    if (aksec_len >= AT_STR_FIELD_MAX) {
        status = AT_STATUS_FAIL;
        goto out;
    }
    AT_NEED(aksec_len);
    memcpy(aksec, &payload[off], aksec_len);
    off += aksec_len;

    AT_NEED(1);
    uint8_t vendor_len = payload[off++];
    if (vendor_len >= AT_STR_FIELD_MAX) {
        status = AT_STATUS_FAIL;
        goto out;
    }
    AT_NEED(vendor_len);
    memcpy(vendor, &payload[off], vendor_len);
    off += vendor_len;

    /* 解析尾部版本与型号字段。 */
    AT_NEED(1);
    uint8_t feature_ver = payload[off++];

    AT_NEED(2);
    uint16_t model_id = AT_READ_U16_BE(&payload[off]);
    off += 2;

    joyinside_log_info(TAG, "Write PID: pid=%u appid=%u feature=%u model=%u",
             (unsigned)pid, (unsigned)appid, (unsigned)feature_ver, (unsigned)model_id);

    /* 按读取命令的字段布局持久化，保证协议往返一致。 */
    char appid_str[32] = {0};
    snprintf(appid_str, sizeof(appid_str), "%d", (int)appid);
    if (dev_info_set(KV_DEV_PID, &pid, sizeof(pid)) != ESP_OK ||
        dev_info_set(KV_JOYINSIDE_APPID, appid_str, (int)strlen(appid_str)) != ESP_OK ||
        dev_info_set(KV_JOYINSIDE_AK_ID, akid, akid_len) != ESP_OK ||
        dev_info_set(KV_JOYINSIDE_AK_SECRET, aksec, aksec_len) != ESP_OK ||
        dev_info_set(KV_JOYINSIDE_VENDORID, vendor, vendor_len) != ESP_OK ||
        dev_info_set(KV_DEV_FEATURE_VERSION, &feature_ver, sizeof(feature_ver)) != ESP_OK ||
        dev_info_set(KV_DEV_MODEL_ID, &model_id, sizeof(model_id)) != ESP_OK) {
        joyinside_log_err(TAG, "Write PID failed: persisting identity keys");
        status = AT_STATUS_FAIL;
    }

out:
    /* 失败时回滚身份字段，并统一通知及响应。 */
    if (status == AT_STATUS_FAIL) {
        identity_rollback();
    }
    app_event_post(APP_EVT_INFO_CHECK);
    drv_at_uart_raw_send(AT_CMD_WRITE_PID_RSP, &status, 1);
    if (scratch) {
        app_mem_free(scratch);
    }
}

#undef AT_NEED

static void handle_restart(const uint8_t *payload, uint16_t len)
{
    /* 确认请求后触发系统重启。 */
    (void)payload;
    (void)len;
    uint8_t status = AT_STATUS_OK;
    drv_at_uart_raw_send(AT_CMD_RESTART_RSP, &status, 1);
    app_event_post(APP_EVT_REBOOT);
}

static void handle_factory_reset(const uint8_t *payload, uint16_t len)
{
    /* 确认请求后触发恢复出厂设置。 */
    (void)payload;
    (void)len;
    uint8_t status = AT_STATUS_OK;
    drv_at_uart_raw_send(AT_CMD_FACTORY_RESET_RSP, &status, 1);
    app_event_post(APP_EVT_FACTORY_RESET);
}

static void handle_sleep(const uint8_t *payload, uint16_t len)
{
    /* 确认请求后触发休眠流程。 */
    (void)payload;
    (void)len;
    uint8_t status = AT_STATUS_OK;
    drv_at_uart_raw_send(AT_CMD_SLEEP_RSP, &status, 1);
    /* 此处先应答，实际断电由事件任务异步执行。 */
    app_event_post(APP_EVT_SLEEP);
}

static void handle_volume_get(const uint8_t *payload, uint16_t len)
{
    /* 读取并返回持久化音量。 */
    (void)payload;
    (void)len;
    int vol = AUDIO_VOLUME_DEFAULT;
    dev_info_get(KV_DEV_VOL, (char *)&vol, sizeof(vol));
    uint8_t v = (uint8_t)vol;
    drv_at_uart_raw_send(AT_CMD_VOLUME_GET_RSP, &v, 1);
}

static void handle_volume_set(const uint8_t *payload, uint16_t len)
{
    /* 校验输入后持久化音量，并通知状态变更。 */
    uint8_t status = AT_STATUS_OK;
    if (!payload || len < 1) {
        joyinside_log_warn(TAG, "Volume set: empty payload");
        status = AT_STATUS_BAD_ARG;
    } else {
        int vol = payload[0];
        esp_err_t err = dev_info_set(KV_DEV_VOL, &vol, sizeof(vol));
        if (err != ESP_OK) {
            joyinside_log_err(TAG, "Volume set failed: persist %s", esp_err_to_name(err));
            status = AT_STATUS_BAD_ARG;
        } else {
            app_event_post_data(APP_EVT_VOLUME_CHANGED, &vol, sizeof(vol));
        }
    }
    drv_at_uart_raw_send(AT_CMD_VOLUME_SET_RSP, &status, 1);
}

static void handle_tone_get(const uint8_t *payload, uint16_t len)
{
    /* 返回兼容旧协议的固定音色数据。 */
    (void)payload;
    (void)len;
    uint8_t tone[AT_TONE_RSP_LEN] = {0};
    drv_at_uart_raw_send(AT_CMD_TONE_GET_RSP, tone, sizeof(tone));
}

static void handle_tone_set(const uint8_t *payload, uint16_t len)
{
    /* 确认暂未持久化的音色设置请求。 */
    (void)payload;
    (void)len;
    uint8_t status = AT_STATUS_OK;
    drv_at_uart_raw_send(AT_CMD_TONE_SET_RSP, &status, 1);
    joyinside_log_info(TAG, "Tone set: accepted (tone persistence not yet implemented)");
}

static float read_f32_be(const uint8_t *data)
{
    /* 将大端字节序数据还原为浮点数。 */
    uint32_t bits = AT_READ_U32_BE(data);
    float value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

static bool gain_to_level(float gain, uint8_t *level)
{
    /* 拒绝无效增益，并限制到设备支持范围。 */
    if (!isfinite(gain)) {
        return false;
    }
    if (gain < 0.0f) {
        gain = 0.0f;
    } else if (gain > 19.0f) {
        gain = 19.0f;
    }
    *level = (uint8_t)(gain + 0.5f);
    return true;
}

static void handle_voice_param_set(const uint8_t *payload, uint16_t len)
{
    /* 解析并应用语音参数。 */
    const uint16_t expected_len = 22;
    uint8_t status = AT_STATUS_OK;

    /* 校验协议长度及扬声器类型。 */
    if (!payload || len != expected_len || payload[21] != 0) {
        joyinside_log_warn(TAG, "Voice params: bad payload len=%u speaker_type=%u",
                           (unsigned)len, (payload && len > 21) ? payload[21] : 0xFF);
        status = AT_STATUS_FAIL;
    } else {
        /* 解码增益与近场唤醒参数。 */
        float mic = read_f32_be(&payload[0]);
        float aec = read_f32_be(&payload[4]);
        uint8_t mic_level;
        uint8_t aec_level;
        uint8_t rms_type = payload[8];
        int32_t rms_p1 = (int32_t)AT_READ_U32_BE(&payload[9]);
        int32_t rms_p2 = (int32_t)AT_READ_U32_BE(&payload[13]);
        int32_t rms_p3 = (int32_t)AT_READ_U32_BE(&payload[17]);

        /* 校验参数后依次配置近场唤醒与音频增益。 */
        if (!gain_to_level(mic, &mic_level) || !gain_to_level(aec, &aec_level)) {
            status = AT_STATUS_FAIL;
        }
#ifdef CONFIG_NEAR_WAKE_ENABLE_DEFAULT
        else if (svc_near_wake_set_rms_params(rms_type, rms_p1, rms_p2, rms_p3) != ESP_OK) {
            status = AT_STATUS_FAIL;
        }
#endif
        else {
            drv_us673_set_mic_aec_gain(mic_level, aec_level);
            joyinside_log_info(TAG, "Voice params: mic=%.2f/%u aec=%.2f/%u rms=%u,%d,%d,%d",
                               (double)mic, mic_level, (double)aec, aec_level, rms_type,
                               (int)rms_p1, (int)rms_p2, (int)rms_p3);
        }
    }

    /* 返回统一处理结果。 */
    drv_at_uart_raw_send(AT_CMD_VOICE_PARAM_SET_RSP, &status, 1);
}

static void handle_spec_prop_change(const uint8_t *payload, uint16_t len)
{
    /* 转发物模型属性变更报告。 */
    if (s_spec_cb) {
        s_spec_cb(SPEC_CMD_PROP_CHANGE_REPORT, payload, len, s_spec_ctx);
    }
}

static void handle_spec_event_trigger(const uint8_t *payload, uint16_t len)
{
    /* 转发物模型事件触发报告。 */
    if (s_spec_cb) {
        s_spec_cb(SPEC_CMD_EVENT_TRIGGER_REPORT, payload, len, s_spec_ctx);
    }
}

static void handle_spec_prop_notify(const uint8_t *payload, uint16_t len)
{
    /* 转发物模型属性通知报告。 */
    if (s_spec_cb) {
        s_spec_cb(SPEC_CMD_PROP_NOTIFY_REPORT, payload, len, s_spec_ctx);
    }
}

static void handle_read_ota_start(const uint8_t *payload, uint16_t len)
{
    /* 转发 OTA 启动读取请求。 */
    if (s_ota_cb) {
        s_ota_cb(AT_CMD_READ_OTA_START, payload, len, s_ota_ctx);
    }
}

static void handle_dialogue_status(const uint8_t *payload, uint16_t len)
{
    /* 转发对话状态请求。 */
    if (s_dialogue_cb) {
        s_dialogue_cb(AT_CMD_DIALOGUE_STATUS_REQ, payload, len, s_dialogue_ctx);
    }
}

static void handle_audio_interruption(const uint8_t *payload, uint16_t len)
{
    /* 转发音频打断请求。 */
    if (s_dialogue_cb) {
        s_dialogue_cb(AT_CMD_AUDIO_INTERUPTION_REQ, payload, len, s_dialogue_ctx);
    }
}

static void handle_mic_enable(const uint8_t *payload, uint16_t len)
{
    /* 转发麦克风启用请求。 */
    if (s_dialogue_cb) {
        s_dialogue_cb(AT_CMD_MIC_ENABLE_REQ, payload, len, s_dialogue_ctx);
    }
}

static void handle_audio_stop(const uint8_t *payload, uint16_t len)
{
    /* 转发音频停止请求。 */
    if (s_dialogue_cb) {
        s_dialogue_cb(AT_CMD_AUDIO_STOP_REQ, payload, len, s_dialogue_ctx);
    }
}

static void handle_tts_enable(const uint8_t *payload, uint16_t len)
{
    /* 转发 TTS 启用请求。 */
    if (s_dialogue_cb) {
        s_dialogue_cb(AT_CMD_TTS_ENABLE_REQ, payload, len, s_dialogue_ctx);
    }
}

static void handle_text_to_speech(const uint8_t *payload, uint16_t len)
{
    /* 转发文本转语音请求。 */
    if (s_dialogue_cb) {
        s_dialogue_cb(AT_CMD_TEXT2SPEECH_REQ, payload, len, s_dialogue_ctx);
    }
}

typedef void (*at_cmd_fn_t)(const uint8_t *payload, uint16_t len);

typedef struct {
    uint16_t    req_id;
    at_cmd_fn_t handler;
} at_cmd_entry_t;

static const at_cmd_entry_t s_cmd_table[] = {
    {AT_CMD_READ_MAC_REQ,            handle_read_mac          },
    {AT_CMD_READ_TIME_REQ,           handle_read_time         },
    {AT_CMD_READ_VERSION_REQ,        handle_read_version      },
    {AT_CMD_READ_STATUS_REQ,         handle_read_status       },
    {AT_CMD_READ_PID_REQ,            handle_read_pid          },
    {AT_CMD_WRITE_PID_REQ,           handle_write_pid         },
    {AT_CMD_RESTART_REQ,             handle_restart           },
    {AT_CMD_FACTORY_RESET_REQ,       handle_factory_reset     },
    {AT_CMD_VOICE_PARAM_SET_REQ,     handle_voice_param_set    },
    {AT_CMD_SLEEP_REQ,               handle_sleep             },
    {SPEC_CMD_PROP_CHANGE_REPORT,    handle_spec_prop_change  },
    {SPEC_CMD_EVENT_TRIGGER_REPORT,  handle_spec_event_trigger},
    {SPEC_CMD_PROP_NOTIFY_REPORT,    handle_spec_prop_notify  },
    {AT_CMD_VOLUME_GET_REQ,          handle_volume_get        },
    {AT_CMD_VOLUME_SET_REQ,          handle_volume_set        },
    {AT_CMD_TONE_GET_REQ,            handle_tone_get          },
    {AT_CMD_TONE_SET_REQ,            handle_tone_set          },
    {AT_CMD_DIALOGUE_STATUS_REQ,     handle_dialogue_status   },
    {AT_CMD_AUDIO_INTERUPTION_REQ,   handle_audio_interruption},
    {AT_CMD_MIC_ENABLE_REQ,          handle_mic_enable        },
    {AT_CMD_AUDIO_STOP_REQ,          handle_audio_stop        },
    {AT_CMD_TTS_ENABLE_REQ,          handle_tts_enable        },
    {AT_CMD_TEXT2SPEECH_REQ,         handle_text_to_speech    },
    {AT_CMD_READ_OTA_START,          handle_read_ota_start    },
};

void at_commands_dispatch(uint16_t action_id, const uint8_t *payload, uint16_t len)
{
    /* 查表分发普通 AT 命令。 */
    for (size_t i = 0; i < sizeof(s_cmd_table) / sizeof(s_cmd_table[0]); i++) {
        if (s_cmd_table[i].req_id == action_id) {
            s_cmd_table[i].handler(payload, len);
            return;
        }
    }
    joyinside_log_warn(TAG, "Unhandled command 0x%04X (len=%u)", action_id, (unsigned)len);
}
