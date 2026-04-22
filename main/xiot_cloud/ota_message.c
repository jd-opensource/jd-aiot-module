#include <string.h>

#include "joyinside_log.h"
#include "object_model.h"
#include "xcp_client.h"
#include "dev_info.h"
#include "ota.h"
#include "cloud.h"

#include "ota_message.h"

#include "version.h"

static char *g_ota_firm_ver = NULL;
void cloud_ota_state_report(void *usr_dat, int ota_state, int result, int percent)
{
    xiot_prop_arg_t args[2];
    xiot_prop_val_t vals[2];

    args[0].info.piid = AC_PIID_OTA_DID;
    args[0].vals = &vals[0];
    args[0].val_cnt = 1;
    vals[0].type = XIOT_PROPERTY_TYPE_STRING;
    vals[0].s = global_get_did();

    args[1].vals = &vals[1];
    args[1].val_cnt = 1;

    int eiid;
    switch (ota_state) {
    case OTA_STATE_FAIL: {
        eiid = AC_EIID_OTA_FAIL;
        args[1].info.piid = AC_PIID_OTA_CODE;
        vals[1].type = XIOT_PROPERTY_TYPE_UINT8;
        vals[1].u = result;
    } break;
    case OTA_STATE_IN_PROGRESS: {
        eiid = AC_EIID_OTA_PROGRESS;
        args[1].info.piid = AC_PIID_PROGRESS;
        vals[1].type = XIOT_PROPERTY_TYPE_UINT8;
        vals[1].u = percent;
    } break;
    case OTA_STATE_SUCCESS: {
        eiid = AC_EIID_OTA_SUCCESS;
        args[1].info.piid = AC_PIID_UPDATE_FIRM;
        vals[1].type = XIOT_PROPERTY_TYPE_STRING;
        vals[1].s = g_ota_firm_ver;
    } break;
    default:
        return;
    }

    char id[21];
    xcp_client_get_packet_id(get_xcp_client_ctx(), id);
    cJSON *evt = xiot_event_occurred_message_create(id, global_get_did(), AC_SRV_OTA, eiid, args, 2);
    xcp_client_send(get_xcp_client_ctx(), evt);
    cJSON_Delete(evt);

    if (ota_state == OTA_STATE_FAIL || ota_state == OTA_STATE_SUCCESS) {
        joyinside_iot_cloud_disconnect();
    }    
}
const char *ac_check_ota(xiot_props_t *p, char *md5)
{
    int firm_ver = 0;
    for (int i = 0; i < p->prop_cnt; i++) {
        if (p->infos[i].piid == AC_PIID_UPDATE_FIRM) {
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING) {
                joyinside_log_err("piid(%d)->firm_ver val_type(%d) not string", AC_PIID_UPDATE_FIRM, p->vals[i].type);
                return NULL;
            }
            // 版本号判断
            if (!strcmp(FIRM_VERSION, p->vals[i].s)) {
                joyinside_log_err("ota firm version is the same, ignored!");
                return NULL;
            }
            firm_ver = 1;
            if (g_ota_firm_ver)
                free(g_ota_firm_ver);
            g_ota_firm_ver = strdup(p->vals[i].s);
            break;
        } else if (p->infos[i].piid == AC_PIID_MD5) {
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING) {
                joyinside_log_err("piid(%d)->firm_ver val_type(%d) not string", AC_PIID_MD5, p->vals[i].type);
                return NULL;
            }
            if (strlen(p->vals[i].s) == OTA_MD5_STRING_LEN) {
                strncpy(md5, p->vals[i].s, OTA_MD5_STRING_LEN);
            }
        }
    }

    if (!firm_ver) {
        joyinside_log_err("not find firm version info, ota fail!");
        return NULL;
    }

    for (int i = 0; i < p->prop_cnt; i++) {
        if (p->infos[i].piid == AC_PIID_URL) {
            if (p->vals[i].type != XIOT_PROPERTY_TYPE_STRING) {
                joyinside_log_err("piid(%d)->firm_url val_type(%d) not string", AC_PIID_URL, p->vals[i].type);
                return NULL;
            }
            return p->vals[i].s;
        }
    }

    joyinside_log_err("not find firm url info, ota fail!");
    return NULL;
}