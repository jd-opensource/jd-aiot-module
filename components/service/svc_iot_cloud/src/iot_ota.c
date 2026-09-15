#include "iot_ota.h"

#include <string.h>

#include "joyinside_log.h"

#include "svc_dev_info.h"
#include "xcp_client.h"
#include "xiot_protocol.h"
#include "iot_cloud.h"
#include "object_model.h"

/* 日志模块标签。 */
static const char *TAG = "iot_ota";

#define IOT_OTA_FIRM_VER_MAX 40
/* OTA 成功事件使用的固件版本。 */
static char g_ota_firm_ver[IOT_OTA_FIRM_VER_MAX];

/**
 * @brief 保存 OTA 成功事件使用的固件版本。
 * @param[in] ver 固件版本字符串，NULL 表示清空。
 */
void iot_ota_set_firm_ver(const char *ver)
{
    /* 未提供版本时清空已保存内容。 */
    if (!ver)
    {
        g_ota_firm_ver[0] = '\0';
        return;
    }

    /* 截断复制版本并保证字符串结尾。 */
    strncpy(g_ota_firm_ver, ver, sizeof(g_ota_firm_ver) - 1);
    g_ota_firm_ver[sizeof(g_ota_firm_ver) - 1] = '\0';
}

/**
 * @brief 根据 OTA 状态组装并发送云端事件。
 * @param[in] usr_data 未使用的回调上下文。
 * @param[in] ota_state OTA 当前状态。
 * @param[in] result OTA 失败结果码。
 * @param[in] percent OTA 下载百分比。
 */
void iot_ota_state_report(void *usr_data, int ota_state, int result, int percent)
{
    (void)usr_data;

    /* 云端客户端句柄。 */
    void *client = iot_cloud_get_client();
    /* 客户端不存在或云端未连接时不发送事件。 */
    if (!client || !iot_cloud_is_connected())
    {
        return;
    }

    /* 设备标识字符串。 */
    char did[64] =
    {
        0
    };
    /* 读取失败或设备标识为空时无法构造事件。 */
    if (dev_info_get(KV_DEV_DID, did, sizeof(did)) != ESP_OK || did[0] == '\0')
    {
        joyinside_log_warn(TAG, "ota state report: no DID");
        return;
    }

    /* 事件属性参数数组。 */
    xiot_prop_arg_t args[2];
    /* 事件属性值数组。 */
    xiot_prop_val_t vals[2];
    memset(args, 0, sizeof(args));
    memset(vals, 0, sizeof(vals));

    args[0].info.piid = AC_PIID_OTA_DID;
    args[0].vals = &vals[0];
    args[0].val_cnt = 1;
    vals[0].type = XIOT_PROPERTY_TYPE_STRING;
    vals[0].s = did;

    args[1].vals = &vals[1];
    args[1].val_cnt = 1;

    /* 待上报的 OTA 事件标识。 */
    int eiid;
    switch (ota_state)
    {
    case OTA_STATE_FAIL:
        /* 失败状态携带结果码。 */
        eiid = AC_EIID_OTA_FAIL;
        args[1].info.piid = AC_PIID_OTA_CODE;
        vals[1].type = XIOT_PROPERTY_TYPE_UINT8;
        vals[1].u = (uint32_t)result;
        break;
    case OTA_STATE_IN_PROGRESS:
        /* 进行中状态携带下载百分比。 */
        eiid = AC_EIID_OTA_PROGRESS;
        args[1].info.piid = AC_PIID_PROGRESS;
        vals[1].type = XIOT_PROPERTY_TYPE_UINT8;
        vals[1].u = (uint32_t)percent;
        break;
    case OTA_STATE_SUCCESS:
        /* 成功状态携带目标固件版本。 */
        eiid = AC_EIID_OTA_SUCCESS;
        args[1].info.piid = AC_PIID_UPDATE_FIRM;
        vals[1].type = XIOT_PROPERTY_TYPE_STRING;
        vals[1].s = g_ota_firm_ver;
        break;
    default:
        /* 未知状态不生成云端事件。 */
        return;
    }

    /* 云端消息包标识。 */
    char ids[21] =
    {
        0
    };
    xcp_client_get_packet_id(client, ids);
    /* 已构造的 OTA 事件消息。 */
    cJSON *evt = xiot_event_occurred_message_create(ids, did, AC_SRV_OTA, eiid, args, 2);
    /* 事件构造成功时发送并释放消息。 */
    if (evt)
    {
        /* 发送失败时记录当前 OTA 状态。 */
        if (xcp_client_send(client, evt) == -1)
        {
            joyinside_log_warn(TAG, "ota state report send failed (state=%d)", ota_state);
        }
        cJSON_Delete(evt);
    }
}

/**
 * @brief 遍历并校验 OTA 属性，填充升级参数。
 * @param[in] p OTA 组合属性集合。
 * @param[out] param 待填充的 OTA 参数。
 * @return 属性类型可接受时返回 0，否则返回 -1。
 */
int xiot_check_ota_message(xiot_props_t *p, xiot_ota_param_t *param)
{
    /* i 为当前属性索引。 */
    for (int i = 0; i < p->prop_cnt; i++)
    {
        /* 当前属性标识。 */
        int piid = p->infos[i].piid;
        /* 固件版本属性。 */
        if (piid == AC_PIID_UPDATE_FIRM)
        {
            /* 固件版本必须是字符串。 */
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING)
            {
                joyinside_log_err(TAG, "piid(%d) firm_ver not string (%d)", AC_PIID_UPDATE_FIRM, p->vals[i].type);
                return -1;
            }
            strncpy(param->version, p->vals[i].s, sizeof(param->version) - 1);
            param->version[sizeof(param->version) - 1] = '\0';
        }
        /* MD5 摘要属性。 */
        else if (piid == AC_PIID_MD5)
        {
            /* MD5 类型错误仅记录，不中止其余字段解析。 */
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING)
            {
                joyinside_log_err(TAG, "piid(%d) md5 not string (%d)", AC_PIID_MD5, p->vals[i].type);
            }
            /* MD5 类型正确时保存字符串。 */
            else
            {
                strncpy(param->md5, p->vals[i].s, sizeof(param->md5) - 1);
                param->md5[sizeof(param->md5) - 1] = '\0';
            }
        }
        /* 固件下载地址属性。 */
        else if (piid == AC_PIID_URL)
        {
            /* 下载地址必须是字符串。 */
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING)
            {
                joyinside_log_err(TAG, "piid(%d) url not string (%d)", AC_PIID_URL, p->vals[i].type);
                return -1;
            }
            strncpy(param->url, p->vals[i].s, sizeof(param->url) - 1);
            param->url[sizeof(param->url) - 1] = '\0';
        }
        /* 固件类型属性。 */
        else if (piid == AC_PIID_FIRMWARE_TYPE)
        {
            /* 固件类型必须是字符串。 */
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING)
            {
                joyinside_log_err(TAG, "piid(%d) type not string (%d)", AC_PIID_FIRMWARE_TYPE, p->vals[i].type);
                return -1;
            }
            strncpy(param->type, p->vals[i].s, sizeof(param->type) - 1);
            param->type[sizeof(param->type) - 1] = '\0';
        }
        /* 固件大小属性。 */
        else if (piid == AC_PIID_FILE_SIZE)
        {
            /* 固件大小必须是 32 位整数。 */
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_INT32)
            {
                joyinside_log_err(TAG, "piid(%d) size not int32 (%d)", AC_PIID_FILE_SIZE, p->vals[i].type);
                return -1;
            }
            param->fireware_size = (uint32_t)p->vals[i].i;
        }
        /* SHA-256 摘要属性。 */
        else if (piid == AC_PIID_SHA256)
        {
            /* SHA-256 摘要必须是字符串。 */
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING)
            {
                joyinside_log_err(TAG, "piid(%d) sha256 not string (%d)", AC_PIID_SHA256, p->vals[i].type);
                return -1;
            }
            strncpy(param->sha256, p->vals[i].s, sizeof(param->sha256) - 1);
            param->sha256[sizeof(param->sha256) - 1] = '\0';
        }
    }
    return 0;
}
