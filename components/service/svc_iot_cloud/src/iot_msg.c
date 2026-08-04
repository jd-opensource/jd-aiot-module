#include "iot_msg.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "joyinside_log.h"

#include "mbedtls/md5.h"

#include "app_event.h"
#include "app_mem.h"
#include "svc_dev_info.h"
#include "joyinside_ota.h"
#include "iot_cloud.h"
#include "iot_property.h"
#include "iot_spec.h"
#include "iot_ota.h"
#include "iot_us673_ota.h"
#include "iot_xmodem_ota.h"
#include "iot_resource.h"
#include "object_model.h"
#include "xmodem.h"          /* joyinside_calculate_file_crc32 */
#include "esp_timer.h"

static const char *TAG = "iot_msg";

/* Object-model queries run on the xcp_client worker thread and reply via param
   (the client). Property read/write and non-OTA actions are bridged to the MCU
   host by iot_spec; the OTA action is handled here (combined firmware via
   joyinside_ota, MCU firmware via the XMODEM bridge); children are answered
   locally until there are child devices. */

/* Reference cloud.c helper: find a typed value inside an action's args by piid. */
static xiot_prop_val_t *find_action_piid(xiot_action_t *action, int piid, int type)
{
    for (int i = 0; i < action->arg_cnt; i++) {
        xiot_prop_arg_t *arg = action->args + i;
        if (arg->info.piid == piid) {
            if (arg->val_cnt <= 0) {
                joyinside_log_err(TAG, "action piid(%d) val_cnt=%d", piid, arg->val_cnt);
                return NULL;
            }
            if (arg->vals->type != type) {
                joyinside_log_err(TAG, "action piid(%d) type=%d != %d", piid, arg->vals->type, type);
                return NULL;
            }
            return arg->vals;
        }
    }
    return NULL;
}

/* OTA action (siid == AC_SRV_OTA); ported from the reference cloud.c OTA branch.
   Runs on the xcp_client worker thread. type == "Firmware" -> combined-firmware
   network OTA (this device + US673); other types -> MCU XMODEM bridge (block B,
   declined for now). Always replies with a well-formed action-result IQ. */
static void ota_action_handle(void *client, const char *id, xiot_query_action_params_t *params)
{
    xiot_action_result_t result = {0};
    result.action.info = params->actions[0].info;
    result.action.arg_cnt = 0;
    result.action.args = NULL;

    xiot_action_t *action = &params->actions[0];
    xiot_prop_val_t *v_firminfo = find_action_piid(action, AC_PIID_FIRM_INFO, XIOT_PROPERTY_TYPE_COMBINATION);
    xiot_prop_val_t *v_did = find_action_piid(action, AC_PIID_OTA_DID, XIOT_PROPERTY_TYPE_STRING);

    char did[64] = {0};
    if (!v_firminfo || !v_did) {
        result.status = -1;
    } else if (dev_info_get(KV_DEV_DID, did, sizeof(did)) != ESP_OK || strcmp(v_did->s, did) != 0) {
        result.status = -1;
        result.description = "did not match";
    } else {
        xiot_ota_param_t ota_param = {0};
        if (xiot_check_ota_message(v_firminfo->p, &ota_param) != 0) {
            result.status = -1;
            result.description = "check ota message error";
        } else if (strcasecmp(ota_param.type, AC_PIID_FIRMWARE_TYPE_MODEL_STRING) == 0) {
            /* Combined firmware: one download carrying the ESP32 image + the
               US673 image. Reject if any OTA is already running (lesson #16):
               joyinside_ota_is_running() covers the ESP32 download phase,
               iot_us673_ota_is_running() the async US673 CIAS push, and
               iot_xmodem_ota_is_running() an in-flight external-host transfer
               whose reboot must not collide with this one. */
            if (joyinside_ota_is_running() || iot_us673_ota_is_running() || iot_xmodem_ota_is_running()) {
                joyinside_log_warn(TAG, "OTA already in progress, reject duplicate action");
                result.status = -1;
                result.description = "ota busy";
            } else {
                result.status = 0;
                result.description = "OK";
                iot_ota_set_firm_ver(ota_param.version);
                joyinside_ota_start(ota_param.url, iot_ota_state_report, ota_param.md5, NULL);
            }
        } else {
            /* MCU firmware for an external host: download it to /mcu, then hand
               it to the XMODEM bridge (ported from the reference cloud.c). The
               download blocks this xcp worker thread — faithful to the reference,
               and acceptable because OTA is exclusive. */
            if (joyinside_ota_is_running() || iot_us673_ota_is_running() || iot_xmodem_ota_is_running()) {
                /* An OTA (including an in-flight XMODEM transfer that outlives its
                   triggering action) is already running. Reject, so we don't
                   delete the /mcu image being streamed out from under it. */
                joyinside_log_warn(TAG, "OTA already in progress, reject MCU OTA action");
                result.status = -1;
                result.description = "ota busy";
            } else {
                char file_path[IOT_OTA_FIRMWARE_NAME_MAX_LEN] = {0};
                snprintf(file_path, sizeof(file_path), "%s/%s.bin", DOWNLOAD_FILE_PATH, ota_param.version);

                /* Delete the previously downloaded image (freeing /mcu space)
                   before fetching the new one. Safe now: the guard above ensures
                   no transfer is reading it. */
                xiot_ota_param_t last = {0};
                if (dev_info_get(KV_MCU_OTA_PARAMS, (char *)&last, sizeof(last)) == ESP_OK &&
                    last.fireware_path[0] != '\0') {
                    spiffs_delete_if_exist(last.fireware_path);
                }

                strncpy(ota_param.fireware_path, file_path, sizeof(ota_param.fireware_path) - 1);
                ota_param.fireware_path[sizeof(ota_param.fireware_path) - 1] = '\0';

                if (file_download(ota_param.url, ota_param.fireware_path,
                                  (int)ota_param.fireware_size, ota_param.md5) != 0) {
                    joyinside_log_err(TAG, "MCU firmware download failed");
                    result.status = -1;
                    result.description = "MCU firmware download failed";
                } else if (joyinside_calculate_file_crc32(ota_param.fireware_path,
                                                          ota_param.fireware_size, &ota_param.crc32) != 0) {
                    joyinside_log_err(TAG, "MCU firmware crc32 failed");
                    result.status = -1;
                    result.description = "calculate crc32 fail";
                } else {
                    result.status = 0;
                    result.description = "OK";
                    /* Persist the params only after a good download+crc, so a
                       stray READ_OTA_START never serves a failed/half image. */
                    if (dev_info_set(KV_MCU_OTA_PARAMS, &ota_param, sizeof(ota_param)) != ESP_OK) {
                        joyinside_log_err(TAG, "MCU OTA: persist params failed");
                    }
                    /* Hand a heap copy to the bridge (it owns and frees it); the
                       READ_OTA_START handler reads the params back from KV. */
                    xiot_ota_param_t *param = (xiot_ota_param_t *)app_mem_calloc_psram(1, sizeof(*param));
                    if (param) {
                        memcpy(param, &ota_param, sizeof(*param));
                        joyinside_log_info(TAG, "MCU OTA: version=%s crc32=0x%08X",
                                 param->version, (unsigned)param->crc32);
                        iot_xmodem_ota_start_at_protocol(param);
                    } else {
                        joyinside_log_err(TAG, "MCU OTA: OOM copying params");
                    }
                }
            }
        }
    }

    cJSON *reply = xiot_action_result_iq_create(id, &result, 1);
    if (reply) {
        xcp_client_send(client, reply);
        cJSON_Delete(reply);
    }
}

static void reply_empty_children(void *client, const char *id)
{
    /* No child devices: reply with an empty summary list. */
    cJSON *reply = xiot_get_children_result_iq_create(id, NULL, 0);
    xcp_client_send(client, reply);
    cJSON_Delete(reply);
}

static void on_dev_unbind(const xiot_message_bind_info_t *info)
{
    char did[64] = {0};
    if (dev_info_get(KV_DEV_DID, did, sizeof(did)) != ESP_OK || !info->did) {
        return;
    }
    if (strcmp(info->did, did) != 0) {
        return;
    }
    /* Faithful to the reference: an unbind for this device wipes provisioning and
       reboots back to BLE setup (app_system's factory-reset handler clears
       ssid/psk/botid/vol, keeping identity). The reference author flagged this as
       a server-side-bug workaround; it is reversible (re-provision) so it is
       ported as-is. See the S2.4 decision note in the handoff. */
    joyinside_log_warn(TAG, "xiot device unbind for this DID; triggering factory reset");
    app_event_post(APP_EVT_FACTORY_RESET);
}

/* Derive and persist the AI-cloud device token from a get-access-key result:
   device_token = lowercase-hex md5(accessKey). Stored to KV as a string, read
   later by ai_outbound to build the voiceCall init's deviceToken JWT. 1:1 with
   the reference cloud.c XIOT_MSG_TYPE_IQ_RESULT_GET_ACCESS_KEY handler. */
static void on_get_access_key(const char *access_key)
{
    if (!access_key || !access_key[0]) {
        joyinside_log_warn(TAG, "get-access-key result empty");
        return;
    }
    unsigned char md5[16];
    if (mbedtls_md5((const unsigned char *)access_key, strlen(access_key), md5) != 0) {
        joyinside_log_err(TAG, "device_token md5 failed");
        return;
    }
    char token[33] = {0};
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 16; i++) {
        token[i * 2]     = hex[(md5[i] >> 4) & 0x0F];
        token[i * 2 + 1] = hex[md5[i] & 0x0F];
    }
    if (dev_info_set(KV_JOYINSIDE_DEVICETOKEN, token, (int)strlen(token)) != ESP_OK) {
        joyinside_log_warn(TAG, "Save device_token failed");
        return;
    }
    joyinside_log_info(TAG, "device_token provisioned");
}

/* Ask the cloud for the access key so we can derive the AI-cloud device token.
   Sent once per connect only when the token is not already in KV. */
static void request_access_key(void *client)
{
    char token[33] = {0};
    if (dev_info_get(KV_JOYINSIDE_DEVICETOKEN, token, sizeof(token)) == ESP_OK && token[0]) {
        return;   /* already have it */
    }
    char id[21] = {0};
    xcp_client_get_packet_id(client, id);
    cJSON *query = xiot_get_access_key_query_iq_create(id);
    if (query) {
        xcp_client_send(client, query);
        cJSON_Delete(query);
        joyinside_log_info(TAG, "get-access-key query sent (device_token missing)");
    }
}

static void start_property_report(void);

void iot_msg_dispatch(void *ctx, xiot_cloud_msg_t *msg, void *param)
{
    (void)ctx;
    joyinside_log_info(TAG, "xiot msg type %d", msg->type);

    switch (msg->type) {
    case XIOT_MSG_TYPE_IQ_QUERY_WRITE_PROP:
        iot_spec_prop_write(msg->id, &msg->write_prop);
        break;
    case XIOT_MSG_TYPE_IQ_QUERY_READ_PROP:
        iot_spec_prop_read(msg->id, &msg->read_prop);
        break;
    case XIOT_MSG_TYPE_IQ_QUERY_INVOKE_ACTIONS:
        if (msg->action_invoke.action_cnt >= 1 &&
            msg->action_invoke.actions[0].info.siid == AC_SRV_OTA) {
            ota_action_handle(param, msg->id, &msg->action_invoke);
        } else {
            iot_spec_invoke_action(msg->id, &msg->action_invoke);
        }
        break;
    case XIOT_MSG_TYPE_IQ_QUERY_READ_CHILDS:
        reply_empty_children(param, msg->id);
        break;
    case XIOT_MSG_TYPE_MESSAGE_DEV_BIND:
        /* TODO(later): persist owner id when the account layer needs it. */
        joyinside_log_info(TAG, "xiot device bound (owner=%s)", msg->dev_bind_unbind.ownerId ? msg->dev_bind_unbind.ownerId : "");
        break;
    case XIOT_MSG_TYPE_MESSAGE_DEV_UNBIND:
        on_dev_unbind(&msg->dev_bind_unbind);
        break;
    case XIOT_MSG_TYPE_IQ_RESULT_GET_ACCESS_KEY:
        on_get_access_key(msg->get_key.access_key);
        break;
    case XIOT_MSG_TYPE_IQ_RESULT_GET_TIMESTAMP:
        /* Time sync via xiot is dormant in the reference (the periodic query is
           never armed); device time comes from BLE/AT. Batch 6 owns the SNTP
           evaluation. Logged as informational only. */
        joyinside_log_info(TAG, "xiot timestamp result received (not consumed)");
        break;
    case XIOT_MSG_TYPE_MESSAGE_CLOUD_READY:
        joyinside_log_info(TAG, "cloud init ready, start property report");
        start_property_report();
        break;
    default:
        joyinside_log_debug(TAG, "xiot msg type %d not handled", msg->type);
        break;
    }
}

/* --- Cloud-init gated property report -----------------------------------------
   The cloud finishes an init step after the link comes up; property/event uploads
   sent before it completes can be dropped. So we hold the initial report until the
   cloud pushes urn:xiot:connection status-changed(ready=true), with a 5s timeout as
   a fallback. Whichever fires first reports; s_report_done makes it run exactly once
   per connect (a late ready after the timeout is ignored). Reset on disconnect so
   the next connect gates again. */
#define CLOUD_READY_TIMEOUT_S   10

static bool s_report_done;
static esp_timer_handle_t s_ready_timeout_timer;

static void start_property_report(void)
{
    if (s_report_done) {
        return;
    }
    s_report_done = true;
    if (s_ready_timeout_timer) {
        esp_timer_stop(s_ready_timeout_timer);   /* no-op if already fired */
    }
    /* Same report as before, only deferred: module props + arm the MCU full-property
       poll. Uses the live client handle (the timeout path has no param to pass). */
    void *client = iot_cloud_get_client();
    iot_property_module_notify(client);
    iot_spec_arm_notify_all(10);
}

static void ready_timeout_cb(void *arg)
{
    (void)arg;
    if (!iot_cloud_is_connected()) {
        return;   /* link dropped before ready; re-gated on next connect */
    }
    joyinside_log_warn(TAG, "cloud-ready not received in %ds, report anyway", CLOUD_READY_TIMEOUT_S);
    start_property_report();
}

static void arm_ready_timeout(void)
{
    if (s_ready_timeout_timer == NULL) {
        const esp_timer_create_args_t args = {
            .callback = ready_timeout_cb,
            .name = "cloud_ready_to",
        };
        if (esp_timer_create(&args, &s_ready_timeout_timer) != ESP_OK) {
            joyinside_log_err(TAG, "create cloud-ready timeout timer failed, report now");
            start_property_report();   /* degrade to old behavior rather than never report */
            return;
        }
    }
    esp_timer_stop(s_ready_timeout_timer);
    esp_timer_start_once(s_ready_timeout_timer, (uint64_t)CLOUD_READY_TIMEOUT_S * 1000000ULL);
}

void iot_connect_cb(void *param, int is_connect)
{
    iot_cloud_set_connected(is_connect != 0);
    if (is_connect) {
        joyinside_log_info(TAG, "xiot control cloud connected");
        /* Defer the property report until cloud init completes (status-changed
           ready) or the 5s fallback fires — sending before then can be dropped. */
        s_report_done = false;
        arm_ready_timeout();
        /* Fetch the access key (once) to derive the AI-cloud device token, the
           JWT key the voiceCall session init requires (see ai_outbound). Not a
           property upload, so it stays here at connect time. */
        request_access_key(param);
        app_event_post(APP_EVT_IOT_CLOUD_CONNECTED);
    } else {
        joyinside_log_warn(TAG, "xiot control cloud disconnected (xcp_client will retry)");
        if (s_ready_timeout_timer) {
            esp_timer_stop(s_ready_timeout_timer);
        }
        s_report_done = false;
        app_event_post(APP_EVT_IOT_CLOUD_DISCONNECTED);
    }
}
