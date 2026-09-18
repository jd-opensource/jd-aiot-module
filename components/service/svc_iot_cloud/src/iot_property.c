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

#define MODULE_PIID_COUNT 18
#define IOT_DID_MAX       64

/* 日志标签，用于标识属性模块输出。 */
static const char *TAG = "iot_property";

/**
 * @brief 释放设备信息属性数组中的字符串值。
 * @param[in,out] vals 待检查并释放字符串成员的属性值数组。
 * @param[in] cnt 属性值数组的元素数量。
 * @return 无。
 */
static void devinfo_val_release(xiot_prop_val_t *vals, int cnt)
{
    /* 遍历索引，用于逐项检查属性值。 */
    for (int i = 0; i < cnt; i++)
    {
        /* 当前值为字符串时，释放其独占的堆内存。 */
        if (vals[i].type == XIOT_PROPERTY_TYPE_STRING)
        {
            free(vals[i].s);
        }
    }
}

/**
 * @brief 读取设备信息字符串并返回可由free释放的副本。
 * @param[in] key 设备信息NVS键名。
 * @return 成功返回字符串副本；键缺失时返回空字符串副本；内存不足返回NULL。
 */
static char *devinfo_string_dup(const char *key)
{
    char value[IOT_DID_MAX] =
    {
        0
    }; /* 接收设备信息字符串的临时缓冲区。 */
    /* 键缺失时保留空字符串，确保通知编码器获得有效字符串指针。 */
    if (dev_info_get(key, value, sizeof(value)) != ESP_OK)
    {
        value[0] = '\0';
    }
    return strdup(value);
}

/**
 * @brief 汇集并上报设备、网络、音频和JoyInside属性。
 * @param[in] client 云端客户端句柄。
 * @param[in] did 设备标识字符串。
 * @return 无。
 */
static void device_devinfo_notify(void *client, const char *did)
{
    /* 属性标识数组，描述本次上报的服务与属性。 */
    xiot_prop_info_t infos[MODULE_PIID_COUNT] =
    {
        0
    };
    /* 属性值数组，保存与属性标识逐项对应的值。 */
    xiot_prop_val_t vals[MODULE_PIID_COUNT] =
    {
        0
    };

    infos[0].did = did;
    infos[0].siid = AC_SRV_DEV_INFO;
    infos[0].piid = AC_PROP_FIRM;
    vals[0].type = XIOT_PROPERTY_TYPE_STRING;
    vals[0].s = strdup(FIRM_VERSION);

    infos[1].did = did;
    infos[1].siid = AC_SRV_DEV_INFO;
    infos[1].piid = AC_PROP_OEM;
    vals[1].type = XIOT_PROPERTY_TYPE_STRING;
    vals[1].s = strdup(HW_OEM);

    infos[2].did = did;
    infos[2].siid = AC_SRV_DEV_INFO;
    infos[2].piid = AC_PROP_HW_VERSION;
    vals[2].type = XIOT_PROPERTY_TYPE_STRING;
    vals[2].s = strdup(HW_VERSION);

    /* 当前 IPv4 地址，用于生成网络属性值。 */
    const char *ip = wifi_manager_get_ip();
    infos[3].did = did;
    infos[3].siid = AC_SRV_WIFI_CONNECTIVITY;
    infos[3].piid = AC_PIID_IPV4_ADDR;
    vals[3].type = XIOT_PROPERTY_TYPE_STRING;
    vals[3].s = ip ? strdup(ip) : NULL;

    /* 当前 MAC 地址，用于生成网络属性值。 */
    const char *mac = wifi_manager_get_mac();
    infos[4].did = did;
    infos[4].siid = AC_SRV_WIFI_CONNECTIVITY;
    infos[4].piid = AC_PIID_MAC_ADDR;
    vals[4].type = XIOT_PROPERTY_TYPE_STRING;
    vals[4].s = mac ? strdup(mac) : NULL;

    /* 当前子网掩码，用于生成网络属性值。 */
    const char *mask = wifi_manager_get_mask();
    infos[5].did = did;
    infos[5].siid = AC_SRV_WIFI_CONNECTIVITY;
    infos[5].piid = AC_PIID_IPV4_SUBNET_MASK;
    vals[5].type = XIOT_PROPERTY_TYPE_STRING;
    vals[5].s = mask ? strdup(mask) : NULL;

    infos[6].did = did;
    infos[6].siid = AC_SRV_WIFI_CONNECTIVITY;
    infos[6].piid = AC_PIID_RSSI;
    vals[6].type = XIOT_PROPERTY_TYPE_INT8;
    vals[6].u = (uint32_t)(int32_t)wifi_manager_get_rssi();

    infos[7].did = did;
    infos[7].siid = AC_SRV_SPEAKER;
    infos[7].piid = AC_PIID_VOLUNE;
    vals[7].type = XIOT_PROPERTY_TYPE_UINT8;
    vals[7].u = (uint8_t)svc_audio_get_volume();

    infos[8].did = did;
    infos[8].siid = AC_SRV_SPEAKER;
    infos[8].piid = AC_PIID_AUDIO_ENABLE;
    vals[8].type = XIOT_PROPERTY_TYPE_BOOL;
    vals[8].u = svc_audio_is_enabled() ? 1U : 0U;

    infos[9].did = did;
    infos[9].siid = AC_SRV_SPEAKER;
    infos[9].piid = AC_PIID_SPEAKER_MUTE;
    vals[9].type = XIOT_PROPERTY_TYPE_BOOL;
    vals[9].u = svc_audio_is_speaker_muted() ? 1U : 0U;

    infos[10].did = did;
    infos[10].siid = AC_SRV_MIC;
    infos[10].piid = AC_PIID_MIC_MUTE;
    vals[10].type = XIOT_PROPERTY_TYPE_BOOL;
    vals[10].u = svc_audio_is_mic_muted() ? 1U : 0U;

    infos[11].did = did;
    infos[11].siid = AC_SRV_JOYINSIDE;
    infos[11].piid = AC_PIID_FULL_DUPLEX;
    vals[11].type = XIOT_PROPERTY_TYPE_BOOL;
    vals[11].u = svc_audio_is_full_duplex() ? 1U : 0U;

    infos[12].did = did;
    infos[12].siid = AC_SRV_JOYINSIDE;
    infos[12].piid = AC_PIID_PERSISTENT_DIALOGUE;
    vals[12].type = XIOT_PROPERTY_TYPE_UINT16;
    vals[12].u = ai_cloud_get_persistent_dialogue();

    infos[13].did = did;
    infos[13].siid = AC_SRV_JOYINSIDE;
    infos[13].piid = AC_PIID_VOICE_WAKEUP;
    vals[13].type = XIOT_PROPERTY_TYPE_BOOL;
    vals[13].u = svc_near_wake_is_voice_enabled() ? 1U : 0U;

    infos[14].did = did;
    infos[14].siid = AC_SRV_JOYINSIDE;
    infos[14].piid = AC_PIID_NEARBY_WAKEUP;
    vals[14].type = XIOT_PROPERTY_TYPE_BOOL;
    vals[14].u = svc_near_wake_is_nearby_enabled() ? 1U : 0U;

    infos[15].did = did;
    infos[15].siid = AC_SRV_JOYINSIDE;
    infos[15].piid = AC_PIID_VENDOR_ID;
    vals[15].type = XIOT_PROPERTY_TYPE_STRING;
    vals[15].s = devinfo_string_dup(KV_JOYINSIDE_VENDORID);

    infos[16].did = did;
    infos[16].siid = AC_SRV_JOYINSIDE;
    infos[16].piid = AC_PIID_BOT_ID;
    vals[16].type = XIOT_PROPERTY_TYPE_STRING;
    vals[16].s = devinfo_string_dup(KV_JOYINSIDE_BOTID);

    infos[17].did = did;
    infos[17].siid = AC_SRV_JOYINSIDE;
    infos[17].piid = AC_PIID_APP_ID;
    vals[17].type = XIOT_PROPERTY_TYPE_STRING;
    vals[17].s = devinfo_string_dup(KV_JOYINSIDE_APPID);

    /* 消息包标识，由客户端生成。 */
    char ids[21] =
    {
        0
    };
    xcp_client_get_packet_id(client, ids);
    /* 待发送的属性通知消息。 */
    cJSON *notify = xiot_property_notify_message_create(ids, infos, vals, MODULE_PIID_COUNT);
    xcp_client_send(client, notify);
    cJSON_Delete(notify);

    devinfo_val_release(vals, MODULE_PIID_COUNT);
}

/**
 * @brief 上报设备模块属性和定时器属性。
 * @param[in] client 云端客户端句柄。
 * @return 无。
 */
void iot_property_module_notify(void *client)
{
    /* 客户端为空时无法发送属性通知。 */
    if (!client)
    {
        joyinside_log_warn(TAG, "module notify skipped: no client");
        return;
    }

    /* 设备标识缓冲区，用于读取并传递 DID。 */
    char did[IOT_DID_MAX] =
    {
        0
    };
    /* DID 读取失败时无法构造合法属性通知。 */
    if (dev_info_get(KV_DEV_DID, did, sizeof(did)) != ESP_OK)
    {
        joyinside_log_warn(TAG, "module notify skipped: no DID");
        return;
    }

    /* 上报模块属性、闹钟属性与定时器属性。 */
    device_devinfo_notify(client, did);
    iot_alarm_notify(client);
    iot_timer_notify(client);
}
