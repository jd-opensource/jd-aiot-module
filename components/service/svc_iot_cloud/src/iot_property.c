#include "iot_property.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "joyinside_log.h"

#include "xcp_client.h"
#include "wifi_manager.h"
#include "svc_dev_info.h"
#include "svc_audio.h"
#include "svc_near_wake.h"
#include "ai_cloud.h"
#include "object_model.h"
#include "iot_alarm.h"
#include "iot_timer.h"
#include "version.h"

/* ========================== iot_property 框架卡 ==========================
 * 职责：按物模型服务把设备本地属性组装成 xiot 属性通知，交给 xcp_client 发出。
 *
 *   来源（入口 2）                  关键链路（本文件）                    去向（出口 1）
 * ① iot_msg.c 连接成功 ─► iot_property_module_notify ─[有 client、读到 DID]┐
 *                                                        └─► local_property_notify ─┐
 * ② iot_alarm.c / iot_timer.c ─► iot_property_notify_batch ─────────────────────────┤
 *                                                                                  ▼
 *                              xiot_property_notify_message_create ─► xcp_client_send ─► 云
 *
 * [前置条件] ① 传入的 client 非空；② 能读到设备 DID；③ 单包属性个数不超过 XCP 单包上限。
 * 时序：填 did → 按服务组装 18 条属性 → 前 4 包发送 → JoyInside 包发送 → 释放字符串值
 * 数据分组：设备信息 3 条、Wi-Fi 4 条、扬声器 3 条、麦克风 1 条、JoyInside 7 条。
 * ======================================================================== */

/* 各物模型服务的属性个数。 */
#define DEV_INFO_PROP_COUNT   3
#define WIFI_PROP_COUNT       4
#define SPEAKER_PROP_COUNT    3
#define MIC_PROP_COUNT        1
#define JOYINSIDE_PROP_COUNT  7

/* 各服务在属性数组里的起始下标，按上报顺序累加。 */
#define DEV_INFO_PROP_OFFSET  0
#define WIFI_PROP_OFFSET      (DEV_INFO_PROP_OFFSET + DEV_INFO_PROP_COUNT)
#define SPEAKER_PROP_OFFSET   (WIFI_PROP_OFFSET + WIFI_PROP_COUNT)
#define MIC_PROP_OFFSET       (SPEAKER_PROP_OFFSET + SPEAKER_PROP_COUNT)
#define JOYINSIDE_PROP_OFFSET (MIC_PROP_OFFSET + MIC_PROP_COUNT)
#define MODULE_PIID_COUNT     (JOYINSIDE_PROP_OFFSET + JOYINSIDE_PROP_COUNT)

/* 云消息包标识缓冲区长度由 object_model.h 的 IOT_PACKET_ID_MAX 统一给出。 */

/* 日志标签，用于标识属性模块输出。 */
static const char *TAG = "iot_property";

/**
 * @brief 释放属性值数组里由本模块分配的字符串。
 * @param[in,out] vals 待检查并释放字符串成员的属性值数组。
 * @param[in] cnt 属性值数组的元素数量。
 * @return 无。
 */
static void devinfo_val_release(xiot_prop_val_t *vals, int cnt)
{
    /* 只有字符串类型的值由本模块 strdup 分配，需要逐个释放。 */
    for (int i = 0; i < cnt; i++)
    {
        if (vals[i].type == XIOT_PROPERTY_TYPE_STRING)
        {
            free(vals[i].s);
        }
    }
}

/**
 * @brief 读取设备信息字符串并返回可由 free 释放的副本。
 * @param[in] key 设备信息键名。
 * @return 读到值时返回副本；键缺失时返回空字符串副本；内存不足返回 NULL。
 */
static char *devinfo_string_dup(const char *key)
{
    char value[DEV_DID_MAX_LEN] = { 0 }; /* 接收设备信息字符串的临时缓冲区。 */

    /* 键缺失时保留空字符串，保证通知编码器拿到有效指针。 */
    if (dev_info_get(key, value, sizeof(value)) != ESP_OK)
    {
        value[0] = '\0';
    }
    return strdup(value);
}

/* 复制 WiFi 字符串属性值；未联网时管理器给 NULL，这里换成空串，免得编码时整个 value 字段消失。 */
static char *wifi_text_dup(const char *text)
{
    return strdup(text ? text : "");
}

/* 填一条字符串属性；text 是 strdup 出来的副本，最后统一释放。 */
static void prop_set_string(xiot_prop_info_t *info, xiot_prop_val_t *val,
                            uint16_t siid, uint16_t piid, char *text)
{
    info->siid = siid;
    info->piid = piid;
    val->type = XIOT_PROPERTY_TYPE_STRING;
    val->s = text;
}

/* 填一条数值属性；type 是 xiot 类型枚举，value 统一按无符号值存放。 */
static void prop_set_number(xiot_prop_info_t *info, xiot_prop_val_t *val,
                            uint16_t siid, uint16_t piid, int type, uint32_t value)
{
    info->siid = siid;
    info->piid = piid;
    val->type = type;
    val->u = value;
}

/* 设备信息服务：固件版本、OEM、硬件版本。 */
static void dev_info_props_fill(xiot_prop_info_t *infos, xiot_prop_val_t *vals)
{
    prop_set_string(&infos[0], &vals[0], AC_SRV_DEV_INFO, AC_PROP_FIRM, strdup(FIRM_VERSION));
    prop_set_string(&infos[1], &vals[1], AC_SRV_DEV_INFO, AC_PROP_OEM, strdup(HW_OEM));
    prop_set_string(&infos[2], &vals[2], AC_SRV_DEV_INFO, AC_PROP_HW_VERSION, strdup(HW_VERSION));
}

/* Wi-Fi 连接服务：IP、MAC、子网掩码取当前值，信号强度取 RSSI。 */
static void wifi_props_fill(xiot_prop_info_t *infos, xiot_prop_val_t *vals)
{
    const char *ip = wifi_manager_get_ip();     /* 当前 IPv4 地址。 */
    const char *mac = wifi_manager_get_mac();   /* 当前 MAC 地址。 */
    const char *mask = wifi_manager_get_mask(); /* 当前子网掩码。 */

    prop_set_string(&infos[0], &vals[0], AC_SRV_WIFI_CONNECTIVITY, AC_PIID_IPV4_ADDR,
                    wifi_text_dup(ip));
    prop_set_string(&infos[1], &vals[1], AC_SRV_WIFI_CONNECTIVITY, AC_PIID_MAC_ADDR,
                    wifi_text_dup(mac));
    prop_set_string(&infos[2], &vals[2], AC_SRV_WIFI_CONNECTIVITY, AC_PIID_IPV4_SUBNET_MASK,
                    wifi_text_dup(mask));
    prop_set_number(&infos[3], &vals[3], AC_SRV_WIFI_CONNECTIVITY, AC_PIID_RSSI,
                    XIOT_PROPERTY_TYPE_INT8, (uint32_t)(int32_t)wifi_manager_get_rssi());
}

/* 扬声器服务：音量、音频开关、扬声器静音。 */
static void speaker_props_fill(xiot_prop_info_t *infos, xiot_prop_val_t *vals)
{
    prop_set_number(&infos[0], &vals[0], AC_SRV_SPEAKER, AC_PIID_VOLUNE,
                    XIOT_PROPERTY_TYPE_UINT8, (uint32_t)(uint8_t)svc_audio_get_volume());
    prop_set_number(&infos[1], &vals[1], AC_SRV_SPEAKER, AC_PIID_AUDIO_ENABLE,
                    XIOT_PROPERTY_TYPE_BOOL, svc_audio_is_enabled() ? 1U : 0U);
    prop_set_number(&infos[2], &vals[2], AC_SRV_SPEAKER, AC_PIID_SPEAKER_MUTE,
                    XIOT_PROPERTY_TYPE_BOOL, svc_audio_is_speaker_muted() ? 1U : 0U);
}

/* 麦克风服务：麦克风静音。 */
static void mic_props_fill(xiot_prop_info_t *infos, xiot_prop_val_t *vals)
{
    prop_set_number(&infos[0], &vals[0], AC_SRV_MIC, AC_PIID_MIC_MUTE,
                    XIOT_PROPERTY_TYPE_BOOL, svc_audio_is_mic_muted() ? 1U : 0U);
}

/* JoyInside 服务：全双工、连续对话秒数、语音/就近唤醒、厂商/机器人/应用标识。 */
static void joyinside_props_fill(xiot_prop_info_t *infos, xiot_prop_val_t *vals)
{
    prop_set_number(&infos[0], &vals[0], AC_SRV_JOYINSIDE, AC_PIID_FULL_DUPLEX,
                    XIOT_PROPERTY_TYPE_BOOL, svc_audio_is_full_duplex() ? 1U : 0U);
    prop_set_number(&infos[1], &vals[1], AC_SRV_JOYINSIDE, AC_PIID_CONTINUOUS_DIALOGUE,
                    XIOT_PROPERTY_TYPE_UINT16, ai_cloud_get_silence_seconds());
    prop_set_number(&infos[2], &vals[2], AC_SRV_JOYINSIDE, AC_PIID_VOICE_WAKEUP,
                    XIOT_PROPERTY_TYPE_BOOL, svc_near_wake_is_voice_enabled() ? 1U : 0U);
    prop_set_number(&infos[3], &vals[3], AC_SRV_JOYINSIDE, AC_PIID_NEARBY_WAKEUP,
                    XIOT_PROPERTY_TYPE_BOOL, svc_near_wake_is_nearby_enabled() ? 1U : 0U);
    prop_set_string(&infos[4], &vals[4], AC_SRV_JOYINSIDE, AC_PIID_VENDOR_ID,
                    devinfo_string_dup(KV_JOYINSIDE_VENDORID));
    prop_set_string(&infos[5], &vals[5], AC_SRV_JOYINSIDE, AC_PIID_BOT_ID,
                    devinfo_string_dup(KV_JOYINSIDE_BOTID));
    prop_set_string(&infos[6], &vals[6], AC_SRV_JOYINSIDE, AC_PIID_APP_ID,
                    devinfo_string_dup(KV_JOYINSIDE_APPID));
}

/* 按包标识构造一条属性通知并发送，发送后立即释放消息。 */
static esp_err_t property_notify_send(void *client, const char *packet_id,
                                      xiot_prop_info_t *infos, xiot_prop_val_t *vals,
                                      int prop_count)
{
    /* 第 1 步：构造属性通知消息，构造失败按内存不足处理。 */
    cJSON *message = xiot_property_notify_message_create(packet_id, infos, vals, prop_count);
    if (!message)
    {
        joyinside_log_err(TAG, "property notify failed: create message");
        return ESP_ERR_NO_MEM;
    }

    /* 第 2 步：发送并释放消息，链路不接受发送时返回失败。 */
    int send_result = xcp_client_send(client, message); /* 发送结果，0 表示成功。 */
    cJSON_Delete(message);
    if (send_result != 0)
    {
        joyinside_log_warn(TAG, "property notify failed: send %d properties", prop_count);
        return ESP_FAIL;
    }
    return ESP_OK;
}

/**
 * @brief 将一组同模块属性合并为一条通知发送。
 * @param[in] client xcp_client 句柄。
 * @param[in] infos 属性标识数组。
 * @param[in] vals 与属性标识逐项对应的属性值数组。
 * @param[in] prop_count 本包包含的属性数量。
 * @return 发送成功返回 ESP_OK；参数、消息构造或发送失败时返回对应错误。
 */
esp_err_t iot_property_notify_batch(void *client, xiot_prop_info_t *infos,
                                    xiot_prop_val_t *vals, int prop_count)
{
    /* 前置条件：客户端和两个属性数组都必须有效。 */
    if (!client || !infos || !vals)
    {
        return ESP_ERR_INVALID_ARG;
    }

    /* 前置条件：至少要有一个待发属性。 */
    if (prop_count <= 0)
    {
        return ESP_ERR_INVALID_ARG;
    }

    /* 第 1 步：取本次通知的包标识，取不到就无法构造通知。 */
    char packet_id[IOT_PACKET_ID_MAX] = { 0 }; /* 本次属性通知的云消息包标识。 */
    if (xcp_client_get_packet_id(client, packet_id) != 0)
    {
        joyinside_log_warn(TAG, "property notify failed: packet id unavailable");
        return ESP_FAIL;
    }

    /* 第 2 步：构造并发送这一包属性。 */
    return property_notify_send(client, packet_id, infos, vals, prop_count);
}

/* 依次发送设备信息、Wi-Fi、扬声器、麦克风四批属性；某批失败就停在该错误上。 */
static esp_err_t local_props_send_required(void *client, xiot_prop_info_t *infos,
                                           xiot_prop_val_t *vals)
{
    esp_err_t status = ESP_OK; /* 批次发送结果，非 ESP_OK 时立即返回。 */

    /* 第 1 批：设备信息服务 3 条。 */
    status = iot_property_notify_batch(client, &infos[DEV_INFO_PROP_OFFSET],
                                       &vals[DEV_INFO_PROP_OFFSET], DEV_INFO_PROP_COUNT);
    if (status != ESP_OK)
    {
        return status;
    }

    /* 第 2 批：Wi-Fi 连接服务 4 条。 */
    status = iot_property_notify_batch(client, &infos[WIFI_PROP_OFFSET],
                                       &vals[WIFI_PROP_OFFSET], WIFI_PROP_COUNT);
    if (status != ESP_OK)
    {
        return status;
    }

    /* 第 3 批：扬声器服务 3 条。 */
    status = iot_property_notify_batch(client, &infos[SPEAKER_PROP_OFFSET],
                                       &vals[SPEAKER_PROP_OFFSET], SPEAKER_PROP_COUNT);
    if (status != ESP_OK)
    {
        return status;
    }

    /* 第 4 批：麦克风服务 1 条。 */
    return iot_property_notify_batch(client, &infos[MIC_PROP_OFFSET],
                                     &vals[MIC_PROP_OFFSET], MIC_PROP_COUNT);
}

/* 组装本设备的 18 条本地属性，按服务分批上报，结束时释放字符串值。 */
static void local_property_notify(void *client, const char *did)
{
    xiot_prop_info_t infos[MODULE_PIID_COUNT] = { 0 }; /* 属性标识，与 vals 逐项对应。 */
    xiot_prop_val_t  vals[MODULE_PIID_COUNT]  = { 0 }; /* 属性值，字符串末尾统一释放。 */

    /* 第 1 步：所有属性的 did 相同，统一填一次。 */
    for (int i = 0; i < MODULE_PIID_COUNT; i++)
    {
        infos[i].did = did;
    }

    /* 第 2 步：按服务分组填属性标识和值。 */
    dev_info_props_fill(&infos[DEV_INFO_PROP_OFFSET], &vals[DEV_INFO_PROP_OFFSET]);
    wifi_props_fill(&infos[WIFI_PROP_OFFSET], &vals[WIFI_PROP_OFFSET]);
    speaker_props_fill(&infos[SPEAKER_PROP_OFFSET], &vals[SPEAKER_PROP_OFFSET]);
    mic_props_fill(&infos[MIC_PROP_OFFSET], &vals[MIC_PROP_OFFSET]);
    joyinside_props_fill(&infos[JOYINSIDE_PROP_OFFSET], &vals[JOYINSIDE_PROP_OFFSET]);

    /* 第 3 步：前四批都成功后，再发 JoyInside 批；该批失败不影响已发出的批次。 */
    if (local_props_send_required(client, infos, vals) == ESP_OK)
    {
        (void)iot_property_notify_batch(client, &infos[JOYINSIDE_PROP_OFFSET],
                                        &vals[JOYINSIDE_PROP_OFFSET], JOYINSIDE_PROP_COUNT);
    }

    /* 收尾：释放字符串属性占用的堆内存。 */
    devinfo_val_release(vals, MODULE_PIID_COUNT);
}

/**
 * @brief 上报设备模块属性和定时器属性。
 * @param[in] client 云端客户端句柄。
 * @return 无。
 */
void iot_property_module_notify(void *client)
{
    /* 前置条件：没有客户端就无法发送属性通知。 */
    if (!client)
    {
        joyinside_log_warn(TAG, "module notify skipped: no client");
        return;
    }

    /* 设备标识缓冲区，用于读 DID 并传给属性通知。 */
    char did[DEV_DID_MAX_LEN] = { 0 };

    /* 前置条件：读不到 DID 就无法构造合法属性通知。 */
    if (dev_info_get(KV_DEV_DID, did, sizeof(did)) != ESP_OK)
    {
        joyinside_log_warn(TAG, "module notify skipped: no DID");
        return;
    }

    /* 第 1 步：按服务上报设备信息、网络、扬声器、麦克风和 JoyInside 本地属性。 */
    local_property_notify(client, did);

    /* 第 2 步：分批上报 24 个闹钟槽位，避免组合属性超过 XCP 单包上限。 */
    iot_alarm_notify(client);

    /* 第 3 步：整包上报 25 个定时器槽位及倒计时状态。 */
    iot_timer_notify(client);
}
