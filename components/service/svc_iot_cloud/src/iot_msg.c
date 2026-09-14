#include "iot_msg.h"
#include "iot_service.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "joyinside_log.h"

#include "mbedtls/md5.h"

#include "app_event.h"
#include "app_mem.h"
#include "app_task.h"
#include "app_task_prio.h"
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
static volatile bool s_mcu_preparing;

static void mcu_ota_end(void)
{
    /* 清除准备状态并发布 MCU OTA 结束事件。 */
    s_mcu_preparing = false;
    app_event_post(APP_EVT_MCU_OTA_END);
}

/* 查询在 xcp_client 工作线程中执行，并通过 param 响应。
   属性读写和非 OTA 动作交给 iot_spec，OTA 在本文件处理。 */

/* 按 PIID 查找动作参数中的指定类型值。 */
static xiot_prop_val_t *find_action_piid(xiot_action_t *action, int piid, int type)
{
    /* 按 PIID 查找并校验动作参数类型。 */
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

/* MCU 本地固件 OTA 任务：由独立任务执行下载和 CRC，避免云端要求 3 秒内响应时
   invoke-actions 被阻塞。响应已返回成功，后续失败通过 OTA 状态事件上报。 */
static void mcu_local_ota_worker(void *arg)
{
    /* 清理旧镜像并下载本地升级包。 */
    xiot_ota_param_t *param = (xiot_ota_param_t *)arg;

    /* 下载前删除旧镜像。 */
    xiot_ota_param_t last = {0};
    if (dev_info_get(KV_MCU_OTA_PARAMS, (char *)&last, sizeof(last)) == ESP_OK &&
        last.fireware_path[0] != '\0') {
        spiffs_delete_if_exist(last.fireware_path);
    }

    if (file_download(param->url, param->fireware_path,
                      (int)param->fireware_size, param->md5) != 0) {
        joyinside_log_err(TAG, "MCU firmware download failed");
        iot_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_DOWNLOAD_FAILED, 0);
        mcu_ota_end();
    } else if (joyinside_calculate_file_crc32(param->fireware_path,
                                              param->fireware_size, &param->crc32) != 0) {
        joyinside_log_err(TAG, "MCU firmware crc32 failed");
        iot_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_VERFICATION_FAILED, 0);
        mcu_ota_end();
    } else {
        /* 校验通过后再保存参数，避免下发坏镜像。 */
        if (dev_info_set(KV_MCU_OTA_PARAMS, param, sizeof(*param)) != ESP_OK) {
            joyinside_log_err(TAG, "MCU OTA: persist params failed");
        }
        /* 交给协议桥接；入队成功后桥接层接管参数。 */
        joyinside_log_info(TAG, "MCU OTA: version=%s crc32=0x%08X",
                 param->version, (unsigned)param->crc32);
        if (iot_xmodem_ota_start_at_protocol(param) == 0) {
            /* 桥接已接收请求，参数后续由桥接回调释放。 */
            s_mcu_preparing = false;
            vTaskDelete(NULL);
            return;
        }
        joyinside_log_err(TAG, "MCU OTA: start_at_protocol failed");
        iot_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_UPDATE_FAILED, 0);
        mcu_ota_end();
    }
    /* 下载、CRC 或协议启动失败时由本任务释放参数。 */
    s_mcu_preparing = false;
    app_mem_free(param);
    vTaskDelete(NULL);
}

/* MCU 流式 OTA 调度任务：在 xcp 工作线程之外启动升级透传会话，避免环形缓冲区分配、
   任务创建和 WRITE_OTA_START 入队阻塞 invoke-actions 响应。 */
static void mcu_stream_ota_worker(void *arg)
{
    /* 启动流式升级会话并处理启动失败。 */
    xiot_ota_param_t *param = (xiot_ota_param_t *)arg;
    if (iot_xmodem_ota_stream_start(param) != 0) {
        /* 启动失败时参数仍归本任务释放。 */
        joyinside_log_err(TAG, "MCU stream OTA start failed");
        iot_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_UPDATE_FAILED, 0);
        mcu_ota_end();
        app_mem_free(param);
    }
    /* 成功后参数由流式会话接管。 */
    s_mcu_preparing = false;
    vTaskDelete(NULL);
}

/**
 * @brief 处理云端 OTA 动作并按固件类型启动对应升级流程。
 * @param[in] client 云端客户端句柄，用于发送动作响应。
 * @param[in] id 动作消息标识，用于关联响应。
 * @param[in] params OTA 动作参数集合。
 * @return 无返回值；处理结果通过云端动作响应发送。
 */
static void ota_action_handle(void *client, const char *id, xiot_query_action_params_t *params)
{
    /* 解析并校验 OTA 动作参数及设备标识。 */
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
            /* 以下任一条件成立即拒绝组合升级：ESP32 OTA 正在运行、US673 OTA 正在运行、
               XMODEM OTA 正在运行、MCU OTA 正在准备或声学测试正在占用录放链路。 */
            if (joyinside_ota_is_running() ||
                iot_us673_ota_is_running() ||
                iot_xmodem_ota_is_running() ||
                s_mcu_preparing ||
                iot_service_audio_test_active())
            {
                joyinside_log_warn(TAG, "OTA already in progress, reject duplicate action");
                result.status = -1;
                result.description = "ota busy";
            }
            else
            {
                result.status = 0;
                result.description = "OK";
                iot_ota_set_firm_ver(ota_param.version);
                app_event_post(APP_EVT_OTA_START);   /* 刷写前停止有声书 */
                joyinside_ota_start(ota_param.url, iot_ota_state_report, ota_param.md5, NULL);
            }
        } else if (ota_param.fireware_size > MCU_FW_LOCAL_MAX_SIZE) {
            /* 以下任一条件成立即拒绝流式 MCU 升级：ESP32 OTA 正在运行、US673 OTA 正在运行、
               XMODEM OTA 正在运行、MCU OTA 正在准备或声学测试正在占用串口与 US673。 */
            if (joyinside_ota_is_running() ||
                iot_us673_ota_is_running() ||
                iot_xmodem_ota_is_running() ||
                s_mcu_preparing ||
                iot_service_audio_test_active())
            {
                joyinside_log_warn(TAG, "OTA already in progress, reject MCU stream OTA action");
                result.status = -1;
                result.description = "ota busy";
            }
            else
            {
                result.status = 0;
                result.description = "OK";
                s_mcu_preparing = true;
                app_event_post(APP_EVT_OTA_START);   /* 流式升级前停止有声书 */
                xiot_ota_param_t *param = (xiot_ota_param_t *)app_mem_calloc_psram(1, sizeof(*param));
                if (param) {
                    memcpy(param, &ota_param, sizeof(*param));
                    app_task_spec_t spec = {
                        .name        = "mcu_stream",
                        .fn          = mcu_stream_ota_worker,
                        .stack_bytes = APP_TASK_STACK_OTA,
                        .priority    = APP_TASK_PRIO_OTA,
                        .core_id     = APP_TASK_CORE_ANY,
                        .caps        = 0,
                    };
                    if (app_task_create(&spec, param, NULL) != ESP_OK) {
                        joyinside_log_err(TAG, "MCU OTA: stream worker task create failed");
                        iot_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_UPDATE_FAILED, 0);
                        mcu_ota_end();
                        app_mem_free(param);
                    }
                } else {
                    joyinside_log_err(TAG, "MCU OTA: OOM copying params");
                    mcu_ota_end();
                    result.status = -1;
                    result.description = "OOM";
                }
            }
        } else {
            /* 以下任一条件成立即拒绝本地 MCU 升级：ESP32 OTA 正在运行、US673 OTA 正在运行、
               XMODEM OTA 正在运行、MCU OTA 正在准备或声学测试正在占用串口与 US673。 */
            if (joyinside_ota_is_running() ||
                iot_us673_ota_is_running() ||
                iot_xmodem_ota_is_running() ||
                s_mcu_preparing ||
                iot_service_audio_test_active())
            {
                /* 升级占用时拒绝删除或传输镜像。 */
                joyinside_log_warn(TAG, "OTA already in progress, reject MCU OTA action");
                result.status = -1;
                result.description = "ota busy";
            }
            else
            {
                result.status = 0;
                result.description = "OK";
                s_mcu_preparing = true;
                app_event_post(APP_EVT_OTA_START);   /* 本地升级前停止有声书 */
                xiot_ota_param_t *param = (xiot_ota_param_t *)app_mem_calloc_psram(1, sizeof(*param));
                if (param) {
                    memcpy(param, &ota_param, sizeof(*param));
                    char file_path[IOT_OTA_FIRMWARE_NAME_MAX_LEN] = {0};
                    snprintf(file_path, sizeof(file_path), "%s/%s.bin", DOWNLOAD_FILE_PATH, ota_param.version);
                    strncpy(param->fireware_path, file_path, sizeof(param->fireware_path) - 1);
                    param->fireware_path[sizeof(param->fireware_path) - 1] = '\0';

                    app_task_spec_t spec = {
                        .name        = "mcu_ota_dl",
                        .fn          = mcu_local_ota_worker,
                        .stack_bytes = APP_TASK_STACK_OTA,
                        .priority    = APP_TASK_PRIO_OTA,
                        .core_id     = APP_TASK_CORE_ANY,
                        .caps        = 0,
                    };
                    if (app_task_create(&spec, param, NULL) != ESP_OK) {
                        joyinside_log_err(TAG, "MCU OTA: worker task create failed");
                        iot_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_DOWNLOAD_FAILED, 0);
                        mcu_ota_end();
                        app_mem_free(param);
                    }
                } else {
                    joyinside_log_err(TAG, "MCU OTA: OOM copying params");
                    mcu_ota_end();
                    result.status = -1;
                    result.description = "OOM";
                }
            }
        }
    }

    /* 构造并发送动作响应。 */
    cJSON *reply = xiot_action_result_iq_create(id, &result, 1);
    if (reply) {
        xcp_client_send(client, reply);
        cJSON_Delete(reply);
    }
}

static void reply_empty_children(void *client, const char *id)
{
    /* 无子设备时返回空摘要列表。 */
    cJSON *reply = xiot_get_children_result_iq_create(id, NULL, 0);
    xcp_client_send(client, reply);
    cJSON_Delete(reply);
}

static void on_dev_unbind(const xiot_message_bind_info_t *info)
{
    /* 校验解绑 DID，仅处理当前设备。 */
    char did[64] = {0};
    if (dev_info_get(KV_DEV_DID, did, sizeof(did)) != ESP_OK || !info->did) {
        return;
    }
    if (strcmp(info->did, did) != 0) {
        return;
    }
    /* 解绑后触发恢复出厂并重回蓝牙配网。 */
    joyinside_log_warn(TAG, "xiot device unbind for this DID; triggering factory reset");
    app_event_post(APP_EVT_FACTORY_RESET);
}

/* 持久化 device_token = accessKey 的小写十六进制 MD5；ai_outbound 从 KV 读取它，
   用于构造 voiceCall 初始化 JWT。 */
static void on_get_access_key(const char *access_key)
{
    /* 校验访问密钥并生成设备令牌。 */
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
    /* 持久化小写十六进制 MD5 令牌。 */
    if (dev_info_set(KV_JOYINSIDE_DEVICETOKEN, token, (int)strlen(token)) != ESP_OK) {
        joyinside_log_warn(TAG, "Save device_token failed");
        return;
    }
    joyinside_log_info(TAG, "device_token provisioned");
}

/* KV 中尚无设备令牌时，请求访问密钥以派生令牌。 */
static void request_access_key(void *client)
{
    /* 缺少设备令牌时请求访问密钥。 */
    char token[33] = {0};
    if (dev_info_get(KV_JOYINSIDE_DEVICETOKEN, token, sizeof(token)) == ESP_OK && token[0]) {
        return;   /* 已存在令牌 */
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

/* 启动受云端初始化状态约束的属性上报。 */
static void start_property_report(void);

void iot_msg_dispatch(void *ctx, xiot_cloud_msg_t *msg, void *param)
{
    /* 按消息类型分派属性、动作及云端事件。 */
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
        /* TODO：账户层需要时再持久化所有者标识。 */
        joyinside_log_info(TAG, "xiot device bound (owner=%s)", msg->dev_bind_unbind.ownerId ? msg->dev_bind_unbind.ownerId : "");
        break;
    case XIOT_MSG_TYPE_MESSAGE_DEV_UNBIND:
        on_dev_unbind(&msg->dev_bind_unbind);
        break;
    case XIOT_MSG_TYPE_IQ_RESULT_GET_ACCESS_KEY:
        on_get_access_key(msg->get_key.access_key);
        break;
    case XIOT_MSG_TYPE_IQ_RESULT_GET_TIMESTAMP:
        /* XIOT 时间同步未启用，设备时间来自 BLE/AT。 */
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

/* --- 云端初始化就绪后上报属性 -----------------------------------------------
   首次属性上报等待云端初始化就绪或超时；每次连接最多执行一次。 */
#define CLOUD_READY_TIMEOUT_S   10

static bool s_report_done;
static esp_timer_handle_t s_ready_timeout_timer;

static void start_property_report(void)
{
    /* 确保每次连接仅启动一次属性上报。 */
    if (s_report_done) {
        return;
    }
    s_report_done = true;
    if (s_ready_timeout_timer) {
        esp_timer_stop(s_ready_timeout_timer);   /* 已触发时无副作用 */
    }
    /* 上报模块属性并安排 MCU 全量属性轮询。 */
    void *client = iot_cloud_get_client();
    iot_property_module_notify(client);
    iot_spec_arm_notify_all(10);
}

static void ready_timeout_cb(void *arg)
{
    /* 连接仍有效时兜底启动属性上报。 */
    (void)arg;
    if (!iot_cloud_is_connected()) {
        return;   /* 断链后等待下次连接 */
    }
    joyinside_log_warn(TAG, "cloud-ready not received in %ds, report anyway", CLOUD_READY_TIMEOUT_S);
    start_property_report();
}

static void arm_ready_timeout(void)
{
    /* 创建或重置云端就绪超时定时器。 */
    if (s_ready_timeout_timer == NULL) {
        const esp_timer_create_args_t args = {
            .callback = ready_timeout_cb,
            .name = "cloud_ready_to",
        };
        if (esp_timer_create(&args, &s_ready_timeout_timer) != ESP_OK) {
            joyinside_log_err(TAG, "create cloud-ready timeout timer failed, report now");
            start_property_report();   /* 创建失败时立即上报 */
            return;
        }
    }
    esp_timer_stop(s_ready_timeout_timer);
    esp_timer_start_once(s_ready_timeout_timer, (uint64_t)CLOUD_READY_TIMEOUT_S * 1000000ULL);
}

void iot_connect_cb(void *param, int is_connect)
{
    /* 更新连接状态并处理连接或断开流程。 */
    iot_cloud_set_connected(is_connect != 0);
    if (is_connect) {
        joyinside_log_info(TAG, "xiot control cloud connected");
        /* 等待云端就绪或超时后上报。 */
        s_report_done = false;
        arm_ready_timeout();
        /* 获取访问密钥以生成 AI 云设备令牌。 */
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
