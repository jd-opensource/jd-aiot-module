#include "iot_property.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "joyinside_log.h"

#include "xcp_client.h"
#include "wifi_manager.h"
#include "svc_dev_info.h"
#include "drv_us673.h"
#include "object_model.h"
#include "iot_timer.h"
#include "version.h"

#define MODULE_PIID_COUNT  9
#define IOT_DID_MAX        64

static const char *TAG = "iot_property";

/* Only STRING values own heap here; timer COMBINATIONs are handled in iot_timer. */
static void devinfo_val_release(xiot_prop_val_t *vals, int cnt)
{
    /* 释放属性值持有的字符串内存。 */
    for (int i = 0; i < cnt; i++) {
        if (vals[i].type == XIOT_PROPERTY_TYPE_STRING) {
            free(vals[i].s);
        }
    }
}

static void device_devinfo_notify(void *client, const char *did)
{
    /* 汇集设备、网络和音频属性并上报，随后释放临时值。 */
    xiot_prop_info_t infos[MODULE_PIID_COUNT] = {0};
    xiot_prop_val_t  vals[MODULE_PIID_COUNT]  = {0};

    infos[0].did = did; infos[0].siid = AC_SRV_DEV_INFO; infos[0].piid = AC_PROP_FIRM;
    vals[0].type = XIOT_PROPERTY_TYPE_STRING; vals[0].s = strdup(FIRM_VERSION);

    infos[1].did = did; infos[1].siid = AC_SRV_DEV_INFO; infos[1].piid = AC_PROP_OEM;
    vals[1].type = XIOT_PROPERTY_TYPE_STRING; vals[1].s = strdup(HW_OEM);

    infos[2].did = did; infos[2].siid = AC_SRV_DEV_INFO; infos[2].piid = AC_PROP_HW_VERSION;
    vals[2].type = XIOT_PROPERTY_TYPE_STRING; vals[2].s = strdup(HW_VERSION);

    const char *ip = wifi_manager_get_ip();
    infos[3].did = did; infos[3].siid = AC_SRV_WIFI_CONNECTIVITY; infos[3].piid = AC_PIID_IPV4_ADDR;
    vals[3].type = XIOT_PROPERTY_TYPE_STRING; vals[3].s = ip ? strdup(ip) : NULL;

    const char *mac = wifi_manager_get_mac();
    infos[4].did = did; infos[4].siid = AC_SRV_WIFI_CONNECTIVITY; infos[4].piid = AC_PIID_MAC_ADDR;
    vals[4].type = XIOT_PROPERTY_TYPE_STRING; vals[4].s = mac ? strdup(mac) : NULL;

    const char *mask = wifi_manager_get_mask();
    infos[5].did = did; infos[5].siid = AC_SRV_WIFI_CONNECTIVITY; infos[5].piid = AC_PIID_IPV4_SUBNET_MASK;
    vals[5].type = XIOT_PROPERTY_TYPE_STRING; vals[5].s = mask ? strdup(mask) : NULL;

    infos[6].did = did; infos[6].siid = AC_SRV_WIFI_CONNECTIVITY; infos[6].piid = AC_PIID_RSSI;
    vals[6].type = XIOT_PROPERTY_TYPE_INT8; vals[6].u = (uint32_t)(int32_t)wifi_manager_get_rssi();

    int vol = AUDIO_VOLUME_DEFAULT;
    dev_info_get(KV_DEV_VOL, (char *)&vol, sizeof(vol));
    infos[7].did = did; infos[7].siid = AC_SRV_SPEAKER; infos[7].piid = AC_PIID_VOLUNE;
    vals[7].type = XIOT_PROPERTY_TYPE_UINT8; vals[7].u = (uint8_t)vol;

    infos[8].did = did; infos[8].siid = AC_SRV_SPEAKER; infos[8].piid = AC_PIID_AUDIO_ENABLE;
    vals[8].type = XIOT_PROPERTY_TYPE_BOOL; vals[8].u = drv_us673_get_wake_enable() ? 1 : 0;

    char ids[21] = {0};
    xcp_client_get_packet_id(client, ids);
    cJSON *notify = xiot_property_notify_message_create(ids, infos, vals, MODULE_PIID_COUNT);
    xcp_client_send(client, notify);
    cJSON_Delete(notify);

    devinfo_val_release(vals, MODULE_PIID_COUNT);
}

void iot_property_module_notify(void *client)
{
    /* 校验云端客户端和设备标识。 */
    if (!client) {
        joyinside_log_warn(TAG, "module notify skipped: no client");
        return;
    }

    char did[IOT_DID_MAX] = {0};
    if (dev_info_get(KV_DEV_DID, did, sizeof(did)) != ESP_OK) {
        joyinside_log_warn(TAG, "module notify skipped: no DID");
        return;
    }

    /* 上报模块属性与定时器属性。 */
    device_devinfo_notify(client, did);
    iot_timer_notify(client);
}
