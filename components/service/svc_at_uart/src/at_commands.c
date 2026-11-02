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
#include "svc_audio.h"
#include "svc_dev_info.h"
#include "drv_at_uart.h"
#include "drv_us673.h"
#include "svc_near_wake.h"
#include "wifi_manager.h"

/* =========================== at_commands 框架卡 ===========================
 * 职责：普通 AT 命令的语义处理——读设备信息、写身份字段、音量/语音参数、转发上层回调
 *
 *   来源（入口 1）                        关键链路（本模块）                去向（出口 3）
 * ① AT 帧（drv_at_uart 接收任务）─► at_commands_dispatch ─► s_cmd_table 查表 ─┬─► 组装应答帧回主板
 *                                                                            ├─► app_event_post 请求重启/休眠
 *                                                                            └─► 物模型/OTA/对话回调转发
 *
 * [前置条件] 只处理 s_cmd_table 登记过的命令号；未登记只记一条 warn，不回包
 * 文件职责：at_commands.c 命令语义与映射表；传输层在 drv_at_uart.c，产测命令在 at_factory.c
 * ========================================================================== */

/** 日志输出使用的模块标签。 */
static const char *TAG = "at_cmd";

/* 应答载荷里的状态字节。 */
#define AT_STATUS_OK      0x00 /* 处理成功 */
#define AT_STATUS_FAIL    0xFF /* 未知错误 */
#define AT_STATUS_BAD_ARG 0x01 /* 参数不合法 */

#define AT_STR_FIELD_MAX 64 /* 单个身份字符串字段上限，单位字节 */
#define AT_TONE_RSP_LEN  32 /* 旧协议固定音色响应长度，单位字节 */

/* 按旧有线格式以大端序读取 16 位身份字段。 */
#define AT_READ_U16_BE(p) ((uint16_t)((p)[0] << 8 | (p)[1]))
/* 按旧有线格式以大端序读取 32 位身份字段。 */
#define AT_READ_U32_BE(p)                                                                          \
    ((uint32_t)((uint32_t)(p)[0] << 24 | (uint32_t)(p)[1] << 16 | (uint32_t)(p)[2] << 8 | (uint32_t)(p)[3]))
/* 按旧有线格式以大端序写入 32 位身份字段并推进偏移量。 */
#define AT_PUT_U32_BE(buf, off, val)                      \
    do                                                    \
    {                                                     \
        (buf)[(off)++] = (uint8_t)(((val) >> 24) & 0xFF); \
        (buf)[(off)++] = (uint8_t)(((val) >> 16) & 0xFF); \
        (buf)[(off)++] = (uint8_t)(((val) >> 8) & 0xFF);  \
        (buf)[(off)++] = (uint8_t)((val) & 0xFF);         \
    } while (0)

/* 0x810D 上报的网络状态取值，与协议文档定义一致。 */
#define AT_NET_STATUS_CONNECTED    0x00 /* 网络连接成功，已取得 IP */
#define AT_NET_STATUS_DISCONNECTED 0x01 /* 网络未连接 */
#define AT_NET_STATUS_NO_IP        0x02 /* WIFI 已连上但未获取到 IP */

/* 0x810D 响应缓冲区上限：状态、rssi 各 1 字节，ipv4 地址/掩码/网关各含 1 字节长度与最长 15 字节点分地址，
    ipv4 地址/掩码/网关之后再跟随两个 ipv6 长度字段各 1 字节。 */
#define AT_NET_STATUS_BUF_MAX 64

/** 物模型异步消息接收回调。 */
static at_uart_async_cb_t s_spec_cb;
/** 传递给物模型异步回调的上下文。 */
static void *s_spec_ctx;
/** OTA 异步消息接收回调。 */
static at_uart_async_cb_t s_ota_cb;
/** 传递给 OTA 异步回调的上下文。 */
static void *s_ota_ctx;
/** 对话异步消息接收回调。 */
static at_uart_async_cb_t s_dialogue_cb;
/** 传递给对话异步回调的上下文。 */
static void *s_dialogue_ctx;

/**
 * @brief 保存物模型异步回调及上下文。
 *
 * @param cb 物模型消息回调。
 * @param ctx 调用回调时传入的上下文。
 * @return 无。
 */
void at_commands_set_spec_handler(at_uart_async_cb_t cb, void *ctx)
{
    s_spec_cb = cb;
    s_spec_ctx = ctx;
}

/**
 * @brief 保存 OTA 异步回调及上下文。
 *
 * @param cb OTA 消息回调。
 * @param ctx 调用回调时传入的上下文。
 * @return 无。
 */
void at_commands_set_ota_handler(at_uart_async_cb_t cb, void *ctx)
{
    s_ota_cb = cb;
    s_ota_ctx = ctx;
}

/**
 * @brief 保存对话异步回调及上下文。
 *
 * @param cb 对话消息回调。
 * @param ctx 调用回调时传入的上下文。
 * @return 无。
 */
void at_commands_set_dialogue_handler(at_uart_async_cb_t cb, void *ctx)
{
    s_dialogue_cb = cb;
    s_dialogue_ctx = ctx;
}

/**
 * @brief 读取蓝牙 MAC 并按文本格式响应。
 *
 * @param payload 请求载荷，本命令不使用。
 * @param len 请求载荷长度，本命令不使用。
 * @return 无。
 */
static void handle_read_mac(const uint8_t *payload, uint16_t len)
{
    (void)payload;
    (void)len;
    /** 保存读取到的蓝牙 MAC 地址字节。 */
    uint8_t mac[6] =
    {
        0
    };
    /** 保存读取蓝牙 MAC 的执行结果。 */
    esp_err_t err = esp_read_mac(mac, ESP_MAC_BT);
    /* 蓝牙 MAC 读取失败时记录错误并终止响应。 */
    if (err != ESP_OK)
    {
        joyinside_log_err(TAG, "Read MAC failed: %s", esp_err_to_name(err));
        return;
    }
    /** 保存冒号分隔的蓝牙 MAC 文本。 */
    char str[18] =
    {
        0
    };
    /** 保存格式化后的 MAC 文本长度。 */
    int n = snprintf(str, sizeof(str), "%02x:%02x:%02x:%02x:%02x:%02x",
                     mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    drv_at_uart_raw_send(AT_CMD_READ_MAC_RSP, (const uint8_t *)str, (uint16_t)n);
}

/**
 * @brief 读取当前时间并按大端序响应。
 *
 * @param payload 请求载荷，本命令不使用。
 * @param len 请求载荷长度，本命令不使用。
 * @return 无。
 */
static void handle_read_time(const uint8_t *payload, uint16_t len)
{
    (void)payload;
    (void)len;
    /** 保存当前 Unix 时间戳。 */
    time_t now = 0;
    time(&now);
    /** 保存大端序时间戳响应数据。 */
    uint8_t buf[4] =
    {
        0
    };
    /** 记录响应缓冲区当前写入偏移。 */
    uint16_t off = 0;
    AT_PUT_U32_BE(buf, off, (uint32_t)now);
    drv_at_uart_raw_send(AT_CMD_READ_TIME_RSP, buf, off);
}

/**
 * @brief 返回当前固件版本。
 *
 * @param payload 请求载荷，本命令不使用。
 * @param len 请求载荷长度，本命令不使用。
 * @return 无。
 */
static void handle_read_version(const uint8_t *payload, uint16_t len)
{
    (void)payload;
    (void)len;
    /** 指向当前固件版本字符串。 */
    const char *ver = FIRM_VERSION;
    drv_at_uart_raw_send(AT_CMD_READ_VERSION_RSP, (const uint8_t *)ver, (uint16_t)strlen(ver));
}

/**
 * @brief 返回当前系统状态。
 *
 * @param payload 请求载荷，本命令不使用。
 * @param len 请求载荷长度，本命令不使用。
 * @return 无。
 */
static void handle_read_status(const uint8_t *payload, uint16_t len)
{
    (void)payload;
    (void)len;
    /** 保存旧协议映射的系统状态值，0xFF 表示未知。 */
    uint8_t st = (uint8_t)app_system_get_state();
    drv_at_uart_raw_send(AT_CMD_READ_STATUS_RSP, &st, 1);
}

/**
 * @brief 按"长度 + 内容"形式向网络状态响应追加一个点分地址字段。
 *
 * @param buf 响应缓冲区。
 * @param off 指向当前写入偏移的变量，函数按实际写入字节数推进。
 * @param text 待追加的地址字符串；为 NULL 时只写入零长度字段。
 * @return 无。
 */
static void net_status_put_str(uint8_t *buf, uint16_t *off, const char *text)
{
    /* 地址字符串为空时长度字段写 0，不再追加内容。 */
    uint8_t text_len = text ? (uint8_t)strlen(text) : 0;
    buf[(*off)++] = text_len;
    /* 长度非零时复制地址内容并推进偏移。 */
    if (text_len > 0)
    {
        memcpy(&buf[*off], text, text_len);
        *off += text_len;
    }
}

/**
 * @brief 读取 wifi_manager 单一状态源并组装网络连接信息响应。
 *
 * 状态映射：已取得 IP 报 0，已开始关联或已关联但等待 DHCP 报 2，其余报 1。
 * 模组当前不支持 ipv6，两个 ipv6 地址按协议只写入零长度字段。
 *
 * @param payload 请求载荷，本命令不使用。
 * @param len 请求载荷长度，本命令不使用。
 * @return 无。
 */
static void handle_net_status(const uint8_t *payload, uint16_t len)
{
    (void)payload;
    (void)len;
    /* 按 0x810D 字段顺序累积状态、rssi、ipv4 地址族与 ipv6 长度字段的响应缓冲区。 */
    uint8_t buf[AT_NET_STATUS_BUF_MAX] =
    {
        0
    };
    /* off 记录响应缓冲区当前写入偏移。 */
    uint16_t off = 0;

    /* 网络状态默认按未连接上报，只有 wifi_manager 明确连上时才改写。 */
    buf[off] = AT_NET_STATUS_DISCONNECTED;
    /* 已取得 IP 时上报网络连接成功。 */
    if (wifi_manager_is_connected())
    {
        buf[off] = AT_NET_STATUS_CONNECTED;
    }
    /* 已开始关联或已关联但仍在等待 DHCP 时上报 WIFI 连上未获取到 IP。 */
    else if (wifi_manager_is_connecting())
    {
        buf[off] = AT_NET_STATUS_NO_IP;
    }
    off++;

    /* rssi 按有符号单字节原样上报，未联网时 wifi_manager 返回 0。 */
    buf[off] = (uint8_t)wifi_manager_get_rssi();
    off++;

    /* 依次追加 ipv4 地址、掩码和网关；未联网时 wifi_manager 返回 NULL，对应字段长度写 0。 */
    net_status_put_str(buf, &off, wifi_manager_get_ip());
    net_status_put_str(buf, &off, wifi_manager_get_mask());
    net_status_put_str(buf, &off, wifi_manager_get_gw());

    /* ipv6 Link-Local 长度字段：模组不支持 ipv6，按协议写 0。 */
    buf[off++] = 0;
    /* ipv6 Global Unicast 长度字段：模组不支持 ipv6，按协议写 0。 */
    buf[off++] = 0;

    drv_at_uart_raw_send(AT_CMD_NET_STATUS_RSP, buf, off);
}

/**
 * @brief 读取设备身份字段并组装协议响应。
 *
 * @param payload 请求载荷，本命令不使用。
 * @param len 请求载荷长度，本命令不使用。
 * @return 无。
 */
static void handle_read_pid(const uint8_t *payload, uint16_t len)
{
    (void)payload;
    (void)len;
    /** 指向设备身份信息响应缓冲区。 */
    uint8_t *buf = (uint8_t *)app_mem_alloc_psram(AT_STR_FIELD_MAX * 5);
    /* 响应缓冲区分配失败时返回空响应。 */
    if (!buf)
    {
        joyinside_log_err(TAG, "Read PID failed: OOM");
        drv_at_uart_raw_send(AT_CMD_READ_PID_RSP, NULL, 0);
        return;
    }
    memset(buf, 0, AT_STR_FIELD_MAX * 5);
    /** 指向身份响应缓冲区当前写入位置。 */
    uint8_t *p = buf;

    /** 保存设备 PID 的协议整数值。 */
    int pid = 0;
    dev_info_get(KV_DEV_PID, (char *)&pid, sizeof(pid));
    pid = (int)AT_READ_U32_BE((uint8_t *)&pid);
    memcpy(p, &pid, sizeof(pid));
    p += sizeof(pid);

    /** 暂存从 Flash 读取的 AppID 文本。 */
    char appid_str[32] =
    {
        0
    };
    dev_info_get(KV_JOYINSIDE_APPID, appid_str, sizeof(appid_str));
    /** 保存由文本转换出的 AppID 协议整数值。 */
    int appid = atoi(appid_str);
    appid = (int)AT_READ_U32_BE((uint8_t *)&appid);
    memcpy(p, &appid, sizeof(appid));
    p += sizeof(appid);

    dev_info_get(KV_JOYINSIDE_AK_ID, (char *)p + 1, AT_STR_FIELD_MAX);
    /** 保存授权标识字符串长度。 */
    uint8_t akid_len = (uint8_t)strlen((char *)p + 1);
    *p = akid_len;
    p += akid_len + 1;

    dev_info_get(KV_JOYINSIDE_AK_SECRET, (char *)p + 1, AT_STR_FIELD_MAX);
    /** 保存授权密钥字符串长度。 */
    uint8_t aksec_len = (uint8_t)strlen((char *)p + 1);
    *p = aksec_len;
    p += aksec_len + 1;

    dev_info_get(KV_JOYINSIDE_VENDORID, (char *)p + 1, AT_STR_FIELD_MAX);
    /** 保存厂商标识字符串长度。 */
    uint8_t vendor_len = (uint8_t)strlen((char *)p + 1);
    *p = vendor_len;
    p += vendor_len + 1;

    /** 保存设备功能版本号。 */
    uint8_t feature_ver = 0;
    dev_info_get(KV_DEV_FEATURE_VERSION, (char *)&feature_ver, sizeof(feature_ver));
    *p = feature_ver;
    p += 1;

    /** 保存设备型号标识。 */
    uint16_t model_id = 0;
    dev_info_get(KV_DEV_MODEL_ID, (char *)&model_id, sizeof(model_id));
    model_id = AT_READ_U16_BE((uint8_t *)&model_id);
    memcpy(p, &model_id, sizeof(model_id));
    p += sizeof(model_id);

    drv_at_uart_raw_send(AT_CMD_READ_PID_RSP, buf, (uint16_t)(p - buf));
    app_mem_free(buf);
}

/**
 * @brief 删除已写入的全部设备身份字段。
 *
 * @return 无。
 */
static void identity_rollback(void)
{
    dev_info_del(KV_DEV_MODEL_ID);
    dev_info_del(KV_DEV_FEATURE_VERSION);
    dev_info_del(KV_JOYINSIDE_VENDORID);
    dev_info_del(KV_JOYINSIDE_AK_SECRET);
    dev_info_del(KV_JOYINSIDE_AK_ID);
    dev_info_del(KV_JOYINSIDE_APPID);
    dev_info_del(KV_DEV_PID);
}

/* 校验解析范围；偏移量加所需长度超过载荷总长时跳转失败出口。 */
#define AT_NEED(n)                              \
    do {                                        \
        if ((uint32_t)off + (n) > len) {        \
            status = AT_STATUS_FAIL;            \
            goto out;                           \
        }                                       \
    } while (0)

/**
 * @brief 仅在设备身份字段变化时写入 NVS。
 *
 * @param key 待比较和写入的 NVS 键。
 * @param value 待写入的字段内容。
 * @param value_len 字段内容字节数。
 * @param changed 任一字段发生变化时置为 true。
 * @return 字段未变化或写入成功返回 ESP_OK；参数或写入失败返回错误码。
 */
static esp_err_t identity_write_if_changed(const char *key,
                                           const void *value,
                                           int value_len,
                                           bool *changed)
{
    /* 键、值、变化标记或字段长度无效时拒绝处理。 */
    if (!key || !value || value_len <= 0 || value_len > AT_STR_FIELD_MAX || !changed)
    {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t current[AT_STR_FIELD_MAX] = {0}; /* 当前 NVS 字段内容，用于逐字节比较。 */
    esp_err_t read_err = dev_info_get(key, (char *)current, value_len); /* 当前字段读取结果。 */
    bool same = read_err == ESP_OK && memcmp(current, value, (size_t)value_len) == 0; /* 新旧字段是否完全一致。 */
    /* 字段内容未变化时跳过 NVS 写入。 */
    if (same)
    {
        return ESP_OK;
    }

    esp_err_t write_err = dev_info_set(key, value, value_len); /* 变化字段写入 NVS 的结果。 */
    /* 字段成功写入后才标记本轮身份已发生变化。 */
    if (write_err == ESP_OK)
    {
        *changed = true;
    }
    return write_err;
}

/**
 * @brief 解析设备身份信息并写入 Flash。
 *
 * @param payload 设备身份协议载荷。
 * @param len 设备身份协议载荷长度。
 * @return 无。
 */
static void handle_write_pid(const uint8_t *payload, uint16_t len)
{
    /** 保存命令处理状态并用于响应。 */
    uint8_t status = AT_STATUS_OK;
    /** 指向三个身份字符串共用的临时缓冲区。 */
    char *scratch = NULL;
    /** 记录请求载荷当前解析偏移。 */
    uint16_t off = 0;
    /** 标记至少一个身份字段与 NVS 当前值不同。 */
    bool identity_changed = false;

    /* 请求载荷指针为空时无法解析身份字段。 */
    if (!payload)
    {
        status = AT_STATUS_FAIL;
        goto out;
    }

    AT_NEED(4);
    /** 保存请求中解析出的设备 PID。 */
    uint32_t pid = AT_READ_U32_BE(&payload[off]);
    off += 4;

    AT_NEED(4);
    /** 保存请求中解析出的 AppID。 */
    uint32_t appid = AT_READ_U32_BE(&payload[off]);
    off += 4;

    scratch = (char *)app_mem_alloc_psram(AT_STR_FIELD_MAX * 3);
    /* 临时字符串缓冲区分配失败时终止处理。 */
    if (!scratch)
    {
        joyinside_log_err(TAG, "Write PID failed: OOM");
        status = AT_STATUS_FAIL;
        goto out;
    }
    memset(scratch, 0, AT_STR_FIELD_MAX * 3);
    /** 指向临时缓冲区中的授权标识字段。 */
    char *akid = scratch;
    /** 指向临时缓冲区中的授权密钥字段。 */
    char *aksec = scratch + AT_STR_FIELD_MAX;
    /** 指向临时缓冲区中的厂商标识字段。 */
    char *vendor = scratch + AT_STR_FIELD_MAX * 2;

    AT_NEED(1);
    /** 保存请求中的授权标识长度。 */
    uint8_t akid_len = payload[off++];
    /* 授权标识长度达到字段上限时拒绝请求。 */
    if (akid_len >= AT_STR_FIELD_MAX)
    {
        status = AT_STATUS_FAIL;
        goto out;
    }
    AT_NEED(akid_len);
    memcpy(akid, &payload[off], akid_len);
    off += akid_len;

    AT_NEED(1);
    /** 保存请求中的授权密钥长度。 */
    uint8_t aksec_len = payload[off++];
    /* 授权密钥长度达到字段上限时拒绝请求。 */
    if (aksec_len >= AT_STR_FIELD_MAX)
    {
        status = AT_STATUS_FAIL;
        goto out;
    }
    AT_NEED(aksec_len);
    memcpy(aksec, &payload[off], aksec_len);
    off += aksec_len;

    AT_NEED(1);
    /** 保存请求中的厂商标识长度。 */
    uint8_t vendor_len = payload[off++];
    /* 厂商标识长度达到字段上限时拒绝请求。 */
    if (vendor_len >= AT_STR_FIELD_MAX)
    {
        status = AT_STATUS_FAIL;
        goto out;
    }
    AT_NEED(vendor_len);
    memcpy(vendor, &payload[off], vendor_len);
    off += vendor_len;

    AT_NEED(1);
    /** 保存请求中的设备功能版本号。 */
    uint8_t feature_ver = payload[off++];

    AT_NEED(2);
    /** 保存请求中的设备型号标识。 */
    uint16_t model_id = AT_READ_U16_BE(&payload[off]);
    off += 2;

    joyinside_log_info(TAG, "Write PID: pid=%u appid=%u feature=%u model=%u",
                       (unsigned)pid, (unsigned)appid, (unsigned)feature_ver, (unsigned)model_id);

    /** 暂存待写入 Flash 的 AppID 文本。 */
    char appid_str[32] =
    {
        0
    };
    snprintf(appid_str, sizeof(appid_str), "%d", (int)appid);
    /* 逐项比较身份字段，仅将变化值写入 NVS；任一写入失败则整体回滚。 */
    if (identity_write_if_changed(KV_DEV_PID, &pid, sizeof(pid), &identity_changed) != ESP_OK ||
        identity_write_if_changed(KV_JOYINSIDE_APPID,
                                  appid_str,
                                  (int)strlen(appid_str),
                                  &identity_changed) != ESP_OK ||
        identity_write_if_changed(KV_JOYINSIDE_AK_ID, akid, akid_len, &identity_changed) != ESP_OK ||
        identity_write_if_changed(KV_JOYINSIDE_AK_SECRET, aksec, aksec_len, &identity_changed) != ESP_OK ||
        identity_write_if_changed(KV_JOYINSIDE_VENDORID, vendor, vendor_len, &identity_changed) != ESP_OK ||
        identity_write_if_changed(KV_DEV_FEATURE_VERSION,
                                  &feature_ver,
                                  sizeof(feature_ver),
                                  &identity_changed) != ESP_OK ||
        identity_write_if_changed(KV_DEV_MODEL_ID, &model_id, sizeof(model_id), &identity_changed) != ESP_OK)
    {
        joyinside_log_err(TAG, "Write PID failed: write identity keys to flash");
        status = AT_STATUS_FAIL;
    }

out:
    /* 身份处理失败时删除可能已写入的全部字段。 */
    if (status == AT_STATUS_FAIL)
    {
        identity_rollback();
    }
    /* 字段实际变化或失败回滚删除身份后，重新评估资料并切换联网流程。 */
    if (identity_changed || status == AT_STATUS_FAIL)
    {
        app_event_post(APP_EVT_INFO_CHECK);
    }
    drv_at_uart_raw_send(AT_CMD_WRITE_PID_RSP, &status, 1);
    /* 已分配临时字符串缓冲区时释放内存。 */
    if (scratch)
    {
        app_mem_free(scratch);
    }
}

#undef AT_NEED

/**
 * @brief 确认请求后触发系统重启。
 *
 * @param payload 请求载荷，本命令不使用。
 * @param len 请求载荷长度，本命令不使用。
 * @return 无。
 */
static void handle_restart(const uint8_t *payload, uint16_t len)
{
    (void)payload;
    (void)len;
    /** 保存重启命令的成功响应状态。 */
    uint8_t status = AT_STATUS_OK;
    drv_at_uart_raw_send(AT_CMD_RESTART_RSP, &status, 1);
    app_event_post(APP_EVT_REBOOT);
}

/**
 * @brief 确认请求后触发恢复出厂设置。
 *
 * @param payload 请求载荷，本命令不使用。
 * @param len 请求载荷长度，本命令不使用。
 * @return 无。
 */
static void handle_factory_reset(const uint8_t *payload, uint16_t len)
{
    (void)payload;
    (void)len;
    /** 保存恢复出厂设置命令的成功响应状态。 */
    uint8_t status = AT_STATUS_OK;
    drv_at_uart_raw_send(AT_CMD_FACTORY_RESET_RSP, &status, 1);
    app_event_post(APP_EVT_FACTORY_RESET);
}

/**
 * @brief 确认请求后触发休眠流程。
 *
 * @param payload 请求载荷，本命令不使用。
 * @param len 请求载荷长度，本命令不使用。
 * @return 无。
 */
static void handle_sleep(const uint8_t *payload, uint16_t len)
{
    (void)payload;
    (void)len;
    /** 保存休眠命令的成功响应状态。 */
    uint8_t status = AT_STATUS_OK;
    drv_at_uart_raw_send(AT_CMD_SLEEP_RSP, &status, 1);
    /* 此处先应答，实际断电由事件任务异步执行。 */
    app_event_post(APP_EVT_SLEEP);
}

/**
 * @brief 校验工作模式取值，写入 Flash 后应答并按新模式重启。
 *
 * @param payload 工作模式载荷，首字节 0 为正式工作、1 为非远程控制模式。
 * @param len 工作模式载荷长度，协议要求固定为 1。
 * @return 无。
 */
static void handle_module_run_mode(const uint8_t *payload, uint16_t len)
{
    /** 保存工作模式设置命令的应答状态，0 为成功、0xFF 为未知错误。 */
    uint8_t status = AT_STATUS_OK;
    /** 保存请求中的模组工作模式，取值 0 为正式工作、1 为非远程控制模式。 */
    int run_mode = 0;
    /* 请求载荷为空或长度不为 1 字节时拒绝设置：
     * - payload 必须指向有效载荷；
     * - len 必须恰好为 1 字节工作模式。
     */
    if (!payload || len != 1)
    {
        joyinside_log_warn(TAG, "Module run mode: bad payload len=%u", (unsigned)len);
        status = AT_STATUS_FAIL;
    }
    /* 请求载荷有效但取值不是协议定义的 0 或 1 时同样拒绝设置。 */
    else if (payload[0] != 0 && payload[0] != 1)
    {
        joyinside_log_warn(TAG, "Module run mode: unsupported mode %u", (unsigned)payload[0]);
        status = AT_STATUS_FAIL;
    }
    /* 取值合法时把工作模式写入 Flash，失败按未知错误应答。 */
    else
    {
        run_mode = payload[0];
        /* 工作模式写入 Flash 失败时返回未知错误。 */
        if (dev_info_set(KV_DEV_RUN_MODE, &run_mode, sizeof(run_mode)) != ESP_OK)
        {
            joyinside_log_err(TAG, "Module run mode: write to flash failed");
            status = AT_STATUS_FAIL;
        }
    }
    drv_at_uart_raw_send(AT_CMD_MODULE_RUN_MODE_RSP, &status, 1);
    /* 工作模式已写入 Flash 时重启，由启动流程按新模式决定加载哪些服务。 */
    if (status == AT_STATUS_OK)
    {
        joyinside_log_info(TAG, "Module run mode: %d, rebooting", run_mode);
        app_event_post(APP_EVT_REBOOT);
    }
}

/**
 * @brief 读取并返回 Flash 中保存的音量。
 *
 * @param payload 请求载荷，本命令不使用。
 * @param len 请求载荷长度，本命令不使用。
 * @return 无。
 */
static void handle_volume_get(const uint8_t *payload, uint16_t len)
{
    (void)payload;
    (void)len;
    /** 保存读取到的音量，读取失败时保留默认值。 */
    int vol = AUDIO_VOLUME_DEFAULT;
    dev_info_get(KV_DEV_VOL, (char *)&vol, sizeof(vol));
    /** 保存协议响应所需的单字节音量。 */
    uint8_t v = (uint8_t)vol;
    drv_at_uart_raw_send(AT_CMD_VOLUME_GET_RSP, &v, 1);
}

/**
 * @brief 校验输入后调用统一音量设置入口。
 *
 * @param payload 音量设置载荷，首字节为目标音量。
 * @param len 音量设置载荷长度。
 * @return 无。
 */
static void handle_volume_set(const uint8_t *payload, uint16_t len)
{
    /** 保存音量设置命令的处理状态。 */
    uint8_t status = AT_STATUS_OK;
    /* 请求载荷为空或长度不足 1 字节时拒绝设置：
     * - payload 必须指向有效载荷；
     * - len 必须至少包含 1 字节音量。
     */
    if (!payload || len < 1)
    {
        joyinside_log_warn(TAG, "Volume set: empty payload");
        status = AT_STATUS_BAD_ARG;
    }
    /* 请求载荷有效且包含音量字节时调用统一入口。 */
    else
    {
        /** 保存请求中的原始音量。 */
        int volume = payload[0];
        /** 保存统一音量设置结果。 */
        esp_err_t err = svc_audio_set_volume(volume, NULL);
        /* 统一音量设置失败时返回参数错误。 */
        if (err != ESP_OK)
        {
            joyinside_log_err(TAG, "Volume set failed: %s", esp_err_to_name(err));
            status = AT_STATUS_BAD_ARG;
        }
    }
    drv_at_uart_raw_send(AT_CMD_VOLUME_SET_RSP, &status, 1);
}

/**
 * @brief 逐路校验唤醒词与命令词灵敏度偏移后调用统一设置入口。
 *
 * @param payload 灵敏度设置载荷，首字节为唤醒词偏移、次字节为命令词偏移，均为单字节有符号数，单位 0.1。
 * @param len 灵敏度设置载荷长度。
 * @return 无。
 */
static void handle_kws_sensitivity_set(const uint8_t *payload, uint16_t len)
{
    /** 保存灵敏度设置命令的处理状态，0 为成功、1 为失败。 */
    uint8_t status = AT_STATUS_OK;
    /* 请求载荷为空或长度不足 2 字节时拒绝设置：
     * - payload 必须指向有效载荷；
     * - len 必须至少包含唤醒词、命令词两路偏移。
     */
    if (!payload || len < 2)
    {
        joyinside_log_warn(TAG, "KWS sensitivity: bad payload len=%u", (unsigned)len);
        status = AT_STATUS_BAD_ARG;
    }
    /* 载荷有效且含两路偏移时逐路做范围校验。 */
    else
    {
        /** 保存唤醒词灵敏度偏移，协议为单字节有符号数；US673 默认阈值 -4，实际阈值 = -4 + 偏移/10.0。 */
        int8_t wakeup_offset_01 = (int8_t)payload[0];
        /** 保存命令词灵敏度偏移，协议为单字节有符号数；US673 默认阈值 -4，实际阈值 = -4 + 偏移/10.0。 */
        int8_t cmd_offset_01 = (int8_t)payload[1];
        /* 任一路偏移超出 -100～+100（即 -10.0～+10.0）时整体拒绝设置。 */
        if (wakeup_offset_01 < SVC_AUDIO_KWS_SENSITIVITY_MIN ||
            wakeup_offset_01 > SVC_AUDIO_KWS_SENSITIVITY_MAX ||
            cmd_offset_01 < SVC_AUDIO_KWS_SENSITIVITY_MIN ||
            cmd_offset_01 > SVC_AUDIO_KWS_SENSITIVITY_MAX)
        {
            joyinside_log_warn(TAG, "KWS sensitivity: offset %d/%d out of range",
                               (int)wakeup_offset_01, (int)cmd_offset_01);
            status = AT_STATUS_BAD_ARG;
        }
        /* 两路偏移都在范围内时调用统一入口下发并写入 Flash，失败时同样返回 1。 */
        else if (svc_audio_set_kws_sensitivity(wakeup_offset_01, cmd_offset_01) != ESP_OK)
        {
            joyinside_log_err(TAG, "KWS sensitivity set failed");
            status = AT_STATUS_BAD_ARG;
        }
    }
    drv_at_uart_raw_send(AT_CMD_KWS_SENSITIVITY_SET_RSP, &status, 1);
}

/**
 * @brief 返回兼容旧协议的固定音色数据。
 *
 * @param payload 请求载荷，本命令不使用。
 * @param len 请求载荷长度，本命令不使用。
 * @return 无。
 */
static void handle_tone_get(const uint8_t *payload, uint16_t len)
{
    (void)payload;
    (void)len;
    /** 保存旧协议要求的固定长度音色响应。 */
    uint8_t tone[AT_TONE_RSP_LEN] =
    {
        0
    };
    drv_at_uart_raw_send(AT_CMD_TONE_GET_RSP, tone, sizeof(tone));
}

/**
 * @brief 确认尚未写入 Flash 的音色设置请求。
 *
 * @param payload 音色设置载荷，当前未使用。
 * @param len 音色设置载荷长度，当前未使用。
 * @return 无。
 */
static void handle_tone_set(const uint8_t *payload, uint16_t len)
{
    (void)payload;
    (void)len;
    /** 保存音色设置命令的成功响应状态。 */
    uint8_t status = AT_STATUS_OK;
    drv_at_uart_raw_send(AT_CMD_TONE_SET_RSP, &status, 1);
    joyinside_log_info(TAG, "Tone set: accepted (write tone to flash not implemented)");
}

/**
 * @brief 将大端字节序数据还原为浮点数。
 *
 * @param data 指向 4 字节大端序浮点位模式。
 * @return 还原后的单精度浮点值。
 */
static float read_f32_be(const uint8_t *data)
{
    /** 保存由大端字节序还原的浮点位模式。 */
    uint32_t bits = AT_READ_U32_BE(data);
    /** 保存位模式对应的单精度浮点值。 */
    float value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

/**
 * @brief 拒绝无效增益，并限制到设备支持范围。
 *
 * @param gain 待转换的浮点增益。
 * @param level 输出四舍五入后的设备增益等级。
 * @return 有限增益转换成功返回 true，否则返回 false。
 */
static bool gain_to_level(float gain, uint8_t *level)
{
    /* 输入增益不是有限数值时拒绝转换。 */
    if (!isfinite(gain))
    {
        return false;
    }
    /* 输入增益低于设备下限时钳位到 0。 */
    if (gain < 0.0f)
    {
        gain = 0.0f;
    }
    /* 输入增益高于设备上限时钳位到 19。 */
    else if (gain > 19.0f)
    {
        gain = 19.0f;
    }
    *level = (uint8_t)(gain + 0.5f);
    return true;
}

/**
 * @brief 解析并应用语音参数。
 *
 * @param payload 语音参数协议载荷。
 * @param len 语音参数协议载荷长度。
 * @return 无。
 */
static void handle_voice_param_set(const uint8_t *payload, uint16_t len)
{
    /** 保存语音参数命令的处理状态。 */
    uint8_t status = AT_STATUS_OK;
    /** 保存曲线参数之前的固定载荷长度，即MIC/AEC/RMS和曲线类型字段的总字节数。 */
    const uint16_t base_len = 22;
    /** 保存请求中的扬声器输出曲线类型。 */
    uint8_t curve_type = 0;
    /** 保存曲线类型要求的参数字节数：默认型0，对数型12，自定义型44。 */
    uint16_t curve_param_len = 0;
    /** 保存待下发给音频服务的音量曲线。 */
    svc_audio_volume_curve_t curve;

    /* 载荷缺失或短于固定22字节时无法解析任何语音参数。 */
    if (!payload || len < base_len)
    {
        joyinside_log_warn(TAG, "Voice params: bad payload len=%u", (unsigned)len);
        status = AT_STATUS_FAIL;
    }
    /* 载荷长度足够时取出扬声器输出曲线类型，并按类型确定后续参数字节数。 */
    else
    {
        /* 曲线类型位于固定字节段的最后一个字节。 */
        curve_type = payload[base_len - 1];
        /* 对数曲线携带max、min、k三个参数。 */
        if (curve_type == SVC_AUDIO_VOLUME_CURVE_TYPE_LOG)
        {
            curve_param_len = 12;
        }
        /* 自定义曲线携带音量1、10...100的11个采样点。 */
        else if (curve_type == SVC_AUDIO_VOLUME_CURVE_TYPE_CUSTOM)
        {
            curve_param_len = 44;
        }
        /* 曲线类型超出协议定义，或载荷长度与类型要求不符时拒绝处理。 */
        if (curve_type > SVC_AUDIO_VOLUME_CURVE_TYPE_CUSTOM || len != base_len + curve_param_len)
        {
            joyinside_log_warn(TAG, "Voice params: bad payload len=%u speaker_type=%u",
                               (unsigned)len, (unsigned)curve_type);
            status = AT_STATUS_FAIL;
        }
    }

    /* 载荷结构合法时解析并应用各项语音参数。 */
    if (status == AT_STATUS_OK)
    {
        /** 保存请求中的麦克风增益。 */
        float mic = read_f32_be(&payload[0]);
        /** 保存请求中的回声消除增益。 */
        float aec = read_f32_be(&payload[4]);
        /** 保存转换后的麦克风增益等级。 */
        uint8_t mic_level;
        /** 保存转换后的回声消除增益等级。 */
        uint8_t aec_level;
        /** 保存近场唤醒 RMS 参数类型。 */
        uint8_t rms_type = payload[8];
        /** 保存近场唤醒第一个 RMS 参数。 */
        int32_t rms_p1 = (int32_t)AT_READ_U32_BE(&payload[9]);
        /** 保存近场唤醒第二个 RMS 参数。 */
        int32_t rms_p2 = (int32_t)AT_READ_U32_BE(&payload[13]);
        /** 保存近场唤醒第三个 RMS 参数。 */
        int32_t rms_p3 = (int32_t)AT_READ_U32_BE(&payload[17]);

        /* 曲线参数整体清零，未使用的参数保持0。 */
        memset(&curve, 0, sizeof(curve));
        curve.type = curve_type;
        /* 逐个还原曲线参数，单位与协议一致，均为dB的100倍。 */
        for (uint16_t i = 0; i < curve_param_len / 4; i++)
        {
            curve.params[i] = (int32_t)AT_READ_U32_BE(&payload[base_len + i * 4]);
        }

        /* 任一增益不是有限值时拒绝应用：
         * - 麦克风增益必须可转换；
         * - 回声消除增益必须可转换。
         */
        if (!gain_to_level(mic, &mic_level) || !gain_to_level(aec, &aec_level))
        {
            status = AT_STATUS_FAIL;
        }
        /* 增益有效但近场唤醒 RMS 参数设置失败时拒绝应用。 */
        else if (svc_near_wake_set_rms_params(rms_type, rms_p1, rms_p2, rms_p3) != ESP_OK)
        {
            status = AT_STATUS_FAIL;
        }
        /* 增益及启用的近场唤醒参数均有效时应用音频增益和音量曲线。 */
        else
        {
            drv_us673_set_mic_aec_gain(mic_level, aec_level);
            /* 曲线下发或写入 Flash 失败时向主机返回失败。 */
            if (svc_audio_set_volume_curve(&curve) != ESP_OK)
            {
                status = AT_STATUS_FAIL;
            }
            joyinside_log_info(TAG, "Voice params: mic=%.2f/%u aec=%.2f/%u rms=%u,%d,%d,%d curve=%u",
                               (double)mic, mic_level, (double)aec, aec_level, rms_type,
                               (int)rms_p1, (int)rms_p2, (int)rms_p3, (unsigned)curve_type);
        }
    }

    drv_at_uart_raw_send(AT_CMD_VOICE_PARAM_SET_RSP, &status, 1);
}

/**
 * @brief 转发物模型属性变更报告。
 *
 * @param payload 属性变更报告载荷。
 * @param len 属性变更报告载荷长度。
 * @return 无。
 */
static void handle_spec_prop_change(const uint8_t *payload, uint16_t len)
{
    /* 已注册物模型回调时转发属性变更报告。 */
    if (s_spec_cb)
    {
        s_spec_cb(SPEC_CMD_PROP_CHANGE_REPORT, payload, len, s_spec_ctx);
    }
}

/**
 * @brief 转发物模型事件触发报告。
 *
 * @param payload 事件触发报告载荷。
 * @param len 事件触发报告载荷长度。
 * @return 无。
 */
static void handle_spec_event_trigger(const uint8_t *payload, uint16_t len)
{
    /* 已注册物模型回调时转发事件触发报告。 */
    if (s_spec_cb)
    {
        s_spec_cb(SPEC_CMD_EVENT_TRIGGER_REPORT, payload, len, s_spec_ctx);
    }
}

/**
 * @brief 转发物模型属性通知报告。
 *
 * @param payload 属性通知报告载荷。
 * @param len 属性通知报告载荷长度。
 * @return 无。
 */
static void handle_spec_prop_notify(const uint8_t *payload, uint16_t len)
{
    /* 已注册物模型回调时转发属性通知报告。 */
    if (s_spec_cb)
    {
        s_spec_cb(SPEC_CMD_PROP_NOTIFY_REPORT, payload, len, s_spec_ctx);
    }
}

/**
 * @brief 转发 OTA 启动读取请求。
 *
 * @param payload OTA 启动读取请求载荷。
 * @param len OTA 启动读取请求载荷长度。
 * @return 无。
 */
static void handle_read_ota_start(const uint8_t *payload, uint16_t len)
{
    /* 已注册 OTA 回调时转发启动读取请求。 */
    if (s_ota_cb)
    {
        s_ota_cb(AT_CMD_READ_OTA_START, payload, len, s_ota_ctx);
    }
}

/**
 * @brief 转发对话状态请求。
 *
 * @param payload 对话状态请求载荷。
 * @param len 对话状态请求载荷长度。
 * @return 无。
 */
static void handle_dialogue_status(const uint8_t *payload, uint16_t len)
{
    /* 已注册对话回调时转发对话状态请求。 */
    if (s_dialogue_cb)
    {
        s_dialogue_cb(AT_CMD_DIALOGUE_STATUS_REQ, payload, len, s_dialogue_ctx);
    }
}

/**
 * @brief 转发音频打断请求。
 *
 * @param payload 音频打断请求载荷。
 * @param len 音频打断请求载荷长度。
 * @return 无。
 */
static void handle_audio_interruption(const uint8_t *payload, uint16_t len)
{
    /* 已注册对话回调时转发音频打断请求。 */
    if (s_dialogue_cb)
    {
        s_dialogue_cb(AT_CMD_AUDIO_INTERUPTION_REQ, payload, len, s_dialogue_ctx);
    }
}

/**
 * @brief 转发麦克风启用请求。
 *
 * @param payload 麦克风启用请求载荷。
 * @param len 麦克风启用请求载荷长度。
 * @return 无。
 */
static void handle_mic_enable(const uint8_t *payload, uint16_t len)
{
    /* 已注册对话回调时转发麦克风启用请求。 */
    if (s_dialogue_cb)
    {
        s_dialogue_cb(AT_CMD_MIC_ENABLE_REQ, payload, len, s_dialogue_ctx);
    }
}

/**
 * @brief 转发音频停止请求。
 *
 * @param payload 音频停止请求载荷。
 * @param len 音频停止请求载荷长度。
 * @return 无。
 */
static void handle_audio_stop(const uint8_t *payload, uint16_t len)
{
    /* 已注册对话回调时转发音频停止请求。 */
    if (s_dialogue_cb)
    {
        s_dialogue_cb(AT_CMD_AUDIO_STOP_REQ, payload, len, s_dialogue_ctx);
    }
}

/**
 * @brief 转发 TTS 启用请求。
 *
 * @param payload TTS 启用请求载荷。
 * @param len TTS 启用请求载荷长度。
 * @return 无。
 */
static void handle_tts_enable(const uint8_t *payload, uint16_t len)
{
    /* 已注册对话回调时转发 TTS 启用请求。 */
    if (s_dialogue_cb)
    {
        s_dialogue_cb(AT_CMD_TTS_ENABLE_REQ, payload, len, s_dialogue_ctx);
    }
}

/**
 * @brief 转发文本转语音请求。
 *
 * @param payload 文本转语音请求载荷。
 * @param len 文本转语音请求载荷长度。
 * @return 无。
 */
static void handle_text_to_speech(const uint8_t *payload, uint16_t len)
{
    /* 已注册对话回调时转发文本转语音请求。 */
    if (s_dialogue_cb)
    {
        s_dialogue_cb(AT_CMD_TEXT2SPEECH_REQ, payload, len, s_dialogue_ctx);
    }
}

/**
 * @brief 按请求设置喇叭 PA 使能，并按 US673 实际状态回包。
 *
 * @param payload 请求载荷，首字节为目标 PA 状态：0 表示音频关，1 表示音频开。
 * @param len 请求载荷长度，协议固定为 1。
 * @return 无；回包载荷为当前 PA 状态，0 表示音频关，1 表示音频开。
 */
static void handle_speaker_pa_enable(const uint8_t *payload, uint16_t len)
{
    /* 载荷为空或长度不足 1 字节时无法确定目标 PA 状态，按协议忽略本次请求。 */
    if (!payload || len < 1)
    {
        joyinside_log_warn(TAG, "Speaker PA: bad payload len=%u", (unsigned)len);
        return;
    }

    /* 请求首字节为目标 PA 状态：1 表示音频开，0 表示音频关。 */
    bool enable = payload[0] ? true : false;
    /* 目标静音状态与请求的 PA 状态相反；本命令只做临时切换，不写入 Flash。 */
    bool muted = !enable;

    /* US673 返回的静音标记与目标一致时返回 ESP_OK，表示设置已生效。 */
    esp_err_t err = drv_us673_set_speaker_muted(muted);
    /* 设置失败（含 US673 实际状态与目标不一致）时读取实际状态用于回包。 */
    if (err != ESP_OK)
    {
        joyinside_log_warn(TAG, "Speaker PA set failed: %s", esp_err_to_name(err));
        /* 读取成功时 muted 被覆盖为 US673 实际状态，读取失败时保留目标状态回包。 */
        (void)drv_us673_get_speaker_muted(&muted);
    }

    /* 回包携带当前 PA 状态，而不是请求的目标值。 */
    uint8_t pa_state = muted ? 0 : 1;
    drv_at_uart_raw_send(AT_CMD_SPEAKER_PA_ENABLE_RSP, &pa_state, 1);
}

/** 普通 AT 命令处理函数签名。 */
typedef void (*at_cmd_fn_t)(const uint8_t *payload, uint16_t len);

/** 普通 AT 命令与处理函数的映射项。 */
typedef struct
{
    /** 请求命令标识。 */
    uint16_t req_id;
    /** 对应的命令处理函数。 */
    at_cmd_fn_t handler;
} at_cmd_entry_t;

/** 普通 AT 请求命令到处理函数的静态映射表。 */
static const at_cmd_entry_t s_cmd_table[] =
{
    { AT_CMD_READ_MAC_REQ,            handle_read_mac },
    { AT_CMD_READ_TIME_REQ,           handle_read_time },
    { AT_CMD_READ_VERSION_REQ,        handle_read_version },
    { AT_CMD_READ_STATUS_REQ,         handle_read_status },
    { AT_CMD_NET_STATUS_REQ,          handle_net_status },
    { AT_CMD_READ_PID_REQ,            handle_read_pid },
    { AT_CMD_WRITE_PID_REQ,           handle_write_pid },
    { AT_CMD_RESTART_REQ,             handle_restart },
    { AT_CMD_FACTORY_RESET_REQ,       handle_factory_reset },
    { AT_CMD_VOICE_PARAM_SET_REQ,     handle_voice_param_set },
    { AT_CMD_MODULE_RUN_MODE_REQ,     handle_module_run_mode },
    { AT_CMD_SLEEP_REQ,               handle_sleep },
    { SPEC_CMD_PROP_CHANGE_REPORT,    handle_spec_prop_change },
    { SPEC_CMD_EVENT_TRIGGER_REPORT,  handle_spec_event_trigger },
    { SPEC_CMD_PROP_NOTIFY_REPORT,    handle_spec_prop_notify },
    { AT_CMD_VOLUME_GET_REQ,          handle_volume_get },
    { AT_CMD_VOLUME_SET_REQ,          handle_volume_set },
    { AT_CMD_KWS_SENSITIVITY_SET_REQ, handle_kws_sensitivity_set },
    { AT_CMD_TONE_GET_REQ,            handle_tone_get },
    { AT_CMD_TONE_SET_REQ,            handle_tone_set },
    { AT_CMD_DIALOGUE_STATUS_REQ,     handle_dialogue_status },
    { AT_CMD_AUDIO_INTERUPTION_REQ,   handle_audio_interruption },
    { AT_CMD_MIC_ENABLE_REQ,          handle_mic_enable },
    { AT_CMD_AUDIO_STOP_REQ,          handle_audio_stop },
    { AT_CMD_TTS_ENABLE_REQ,          handle_tts_enable },
    { AT_CMD_TEXT2SPEECH_REQ,         handle_text_to_speech },
    { AT_CMD_SPEAKER_PA_ENABLE_REQ,   handle_speaker_pa_enable },
    { AT_CMD_READ_OTA_START,          handle_read_ota_start },
};

/**
 * @brief 查表分发普通 AT 命令。
 *
 * @param action_id 待分发的请求命令标识。
 * @param payload 请求载荷。
 * @param len 请求载荷长度。
 * @return 无。
 */
void at_commands_dispatch(uint16_t action_id, const uint8_t *payload, uint16_t len)
{
    /** i 表示当前检查的命令映射表索引。 */
    /* 逐项遍历命令映射表以查找匹配处理函数。 */
    for (size_t i = 0; i < sizeof(s_cmd_table) / sizeof(s_cmd_table[0]); i++)
    {
        /* 当前映射项的请求标识与输入命令一致时执行处理。 */
        if (s_cmd_table[i].req_id == action_id)
        {
            s_cmd_table[i].handler(payload, len);
            return;
        }
    }
    joyinside_log_warn(TAG, "Unhandled command 0x%04X (len=%u)", action_id, (unsigned)len);
}
