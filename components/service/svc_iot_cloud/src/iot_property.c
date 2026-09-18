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
#include "object_model.h"
#include "iot_timer.h"
#include "version.h"

#define MODULE_PIID_COUNT 11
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
 * @brief 汇集并上报设备、网络和扬声器属性。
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

    /* 上报模块属性与定时器属性。 */
    device_devinfo_notify(client, did);
    iot_timer_notify(client);
}
