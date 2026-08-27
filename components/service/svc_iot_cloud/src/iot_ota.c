#include "iot_ota.h"

#include <string.h>

#include "joyinside_log.h"

#include "svc_dev_info.h"
#include "xcp_client.h"
#include "xiot_protocol.h"
#include "iot_cloud.h"
#include "object_model.h"

static const char *TAG = "iot_ota";

#define IOT_OTA_FIRM_VER_MAX  40
static char g_ota_firm_ver[IOT_OTA_FIRM_VER_MAX];

void iot_ota_set_firm_ver(const char *ver)
{
    /* 保存 OTA 成功上报使用的固件版本。 */
    if (!ver) {
        g_ota_firm_ver[0] = '\0';
        return;
    }
    strncpy(g_ota_firm_ver, ver, sizeof(g_ota_firm_ver) - 1);
    g_ota_firm_ver[sizeof(g_ota_firm_ver) - 1] = '\0';
}

void iot_ota_state_report(void *usr_data, int ota_state, int result, int percent)
{
    /* 根据 OTA 状态组装并发送对应云端事件。 */
    (void)usr_data;
    void *client = iot_cloud_get_client();
    if (!client || !iot_cloud_is_connected()) {
        return;
    }

    char did[64] = {0};
    if (dev_info_get(KV_DEV_DID, did, sizeof(did)) != ESP_OK || did[0] == '\0') {
        joyinside_log_warn(TAG, "ota state report: no DID");
        return;
    }

    xiot_prop_arg_t args[2];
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

    /* 按失败、进度或成功状态填写事件参数。 */
    int eiid;
    switch (ota_state) {
    case OTA_STATE_FAIL:
        eiid = AC_EIID_OTA_FAIL;
        args[1].info.piid = AC_PIID_OTA_CODE;
        vals[1].type = XIOT_PROPERTY_TYPE_UINT8;
        vals[1].u = (uint32_t)result;
        break;
    case OTA_STATE_IN_PROGRESS:
        eiid = AC_EIID_OTA_PROGRESS;
        args[1].info.piid = AC_PIID_PROGRESS;
        vals[1].type = XIOT_PROPERTY_TYPE_UINT8;
        vals[1].u = (uint32_t)percent;
        break;
    case OTA_STATE_SUCCESS:
        eiid = AC_EIID_OTA_SUCCESS;
        args[1].info.piid = AC_PIID_UPDATE_FIRM;
        vals[1].type = XIOT_PROPERTY_TYPE_STRING;
        vals[1].s = g_ota_firm_ver;
        break;
    default:
        return;
    }

    char ids[21] = {0};
    xcp_client_get_packet_id(client, ids);
    cJSON *evt = xiot_event_occurred_message_create(ids, did, AC_SRV_OTA, eiid, args, 2);
    if (evt) {
        if (xcp_client_send(client, evt) == -1) {
            joyinside_log_warn(TAG, "ota state report send failed (state=%d)", ota_state);
        }
        cJSON_Delete(evt);
    }
}

int xiot_check_ota_message(xiot_props_t *p, xiot_ota_param_t *param)
{
    /* 遍历并校验 OTA 属性，填充升级参数。 */
    for (int i = 0; i < p->prop_cnt; i++) {
        int piid = p->infos[i].piid;
        if (piid == AC_PIID_UPDATE_FIRM) {
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING) {
                joyinside_log_err(TAG, "piid(%d) firm_ver not string (%d)", AC_PIID_UPDATE_FIRM, p->vals[i].type);
                return -1;
            }
            strncpy(param->version, p->vals[i].s, sizeof(param->version) - 1);
            param->version[sizeof(param->version) - 1] = '\0';
        } else if (piid == AC_PIID_MD5) {
            /* MD5 类型错误仅记录，不中止其余字段解析。 */
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING) {
                joyinside_log_err(TAG, "piid(%d) md5 not string (%d)", AC_PIID_MD5, p->vals[i].type);
            } else {
                strncpy(param->md5, p->vals[i].s, sizeof(param->md5) - 1);
                param->md5[sizeof(param->md5) - 1] = '\0';
            }
        } else if (piid == AC_PIID_URL) {
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING) {
                joyinside_log_err(TAG, "piid(%d) url not string (%d)", AC_PIID_URL, p->vals[i].type);
                return -1;
            }
            strncpy(param->url, p->vals[i].s, sizeof(param->url) - 1);
            param->url[sizeof(param->url) - 1] = '\0';
        } else if (piid == AC_PIID_FIRMWARE_TYPE) {
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING) {
                joyinside_log_err(TAG, "piid(%d) type not string (%d)", AC_PIID_FIRMWARE_TYPE, p->vals[i].type);
                return -1;
            }
            strncpy(param->type, p->vals[i].s, sizeof(param->type) - 1);
            param->type[sizeof(param->type) - 1] = '\0';
        } else if (piid == AC_PIID_FILE_SIZE) {
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_INT32) {
                joyinside_log_err(TAG, "piid(%d) size not int32 (%d)", AC_PIID_FILE_SIZE, p->vals[i].type);
                return -1;
            }
            param->fireware_size = (uint32_t)p->vals[i].i;
        } else if (piid == AC_PIID_SHA256) {
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING) {
                joyinside_log_err(TAG, "piid(%d) sha256 not string (%d)", AC_PIID_SHA256, p->vals[i].type);
                return -1;
            }
            strncpy(param->sha256, p->vals[i].s, sizeof(param->sha256) - 1);
            param->sha256[sizeof(param->sha256) - 1] = '\0';
        }
    }
    return 0;
}

