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
#include "xmodem.h" /* joyinside_calculate_file_crc32 */
#include "esp_timer.h"

/* 云消息模块日志标签。 */
static const char *TAG = "iot_msg";
/* MCU OTA 是否处于参数准备阶段。 */
static volatile bool s_mcu_preparing;

/**
 * @brief 结束 MCU OTA 准备阶段并发布结束事件。
 * @return 无返回值。
 */
static void mcu_ota_end(void)
{
    /* 清除准备状态并发布 MCU OTA 结束事件。 */
    s_mcu_preparing = false;
    app_event_post(APP_EVT_MCU_OTA_END);
}

/* 查询在 xcp_client 工作线程中执行，并通过 param 响应。
   属性读写和非 OTA 动作交给 iot_spec，OTA 在本文件处理。 */

/**
 * @brief 按 PIID 查找并校验动作参数值。
 * @param[in] action 待检索的动作参数集合。
 * @param[in] piid 目标参数标识。
 * @param[in] type 目标参数类型。
 * @return 匹配的参数值；未找到或校验失败时返回 NULL。
 */
static xiot_prop_val_t *find_action_piid(xiot_action_t *action, int piid, int type)
{
    /* i 表示当前遍历的动作参数索引。 */
    for (int i = 0; i < action->arg_cnt; i++)
    {
        /* arg 指向当前待校验的动作参数。 */
        xiot_prop_arg_t *arg = action->args + i;

        /* 当前参数 PIID 与目标 PIID 相同时校验其值。 */
        if (arg->info.piid == piid)
        {
            /* 当前参数没有可用值时返回失败。 */
            if (arg->val_cnt <= 0)
            {
                joyinside_log_err(TAG, "action piid(%d) val_cnt=%d", piid, arg->val_cnt);
                return NULL;
            }
            /* 当前参数类型与目标类型不一致时返回失败。 */
            if (arg->vals->type != type)
            {
                joyinside_log_err(TAG, "action piid(%d) type=%d != %d", piid, arg->vals->type, type);
                return NULL;
            }
            return arg->vals;
        }
    }
    return NULL;
}

/**
 * @brief 下载并校验本地 MCU 固件，再启动协议桥接升级。
 * @param[in] arg 指向待处理的 MCU OTA 参数。
 * @return 无返回值；任务完成后自行删除。
 */
static void mcu_local_ota_worker(void *arg)
{
    /* param 指向本任务负责处理的 MCU OTA 参数。 */
    xiot_ota_param_t *param = (xiot_ota_param_t *)arg;

    /* last 保存从 Flash 读取的上次 MCU OTA 参数。 */
    xiot_ota_param_t last =
    {
        0
    };

    /* 子条件：已读取旧参数；子条件：旧固件路径非空。 */
    if (dev_info_get(KV_MCU_OTA_PARAMS, (char *)&last, sizeof(last)) == ESP_OK && last.fireware_path[0] != '\0')
    {
        spiffs_delete_if_exist(last.fireware_path);
    }

    /* 固件下载失败时上报下载错误并结束准备阶段。 */
    if (file_download(param->url, param->fireware_path, (int)param->fireware_size, param->md5) != 0)
    {
        joyinside_log_err(TAG, "MCU firmware download failed");
        iot_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_DOWNLOAD_FAILED, 0);
        mcu_ota_end();
    }
    /* 下载成功但 CRC32 计算失败时上报校验错误。 */
    else if (joyinside_calculate_file_crc32(param->fireware_path, param->fireware_size, &param->crc32) != 0)
    {
        joyinside_log_err(TAG, "MCU firmware crc32 failed");
        iot_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_VERFICATION_FAILED, 0);
        mcu_ota_end();
    }
    /* 下载和 CRC32 校验均成功时将参数写入 Flash 并启动桥接。 */
    else
    {
        /* OTA 参数写入 Flash 失败时仅记录错误，仍继续启动桥接。 */
        if (dev_info_set(KV_MCU_OTA_PARAMS, param, sizeof(*param)) != ESP_OK)
        {
            joyinside_log_err(TAG, "MCU OTA: write params to Flash failed");
        }
        /* 交给协议桥接；入队成功后桥接层接管参数。 */
        joyinside_log_info(TAG, "MCU OTA: version=%s crc32=0x%08X", param->version, (unsigned)param->crc32);
        /* 协议桥接接受请求时由桥接层接管参数。 */
        if (iot_xmodem_ota_start_at_protocol(param) == 0)
        {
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

/**
 * @brief 在云工作线程外启动 MCU 流式 OTA 会话。
 * @param[in] arg 指向待处理的 MCU OTA 参数。
 * @return 无返回值；任务完成后自行删除。
 */
static void mcu_stream_ota_worker(void *arg)
{
    /* param 指向流式 OTA 会话参数。 */
    xiot_ota_param_t *param = (xiot_ota_param_t *)arg;

    /* 流式 OTA 会话启动失败时上报错误并释放参数。 */
    if (iot_xmodem_ota_stream_start(param) != 0)
    {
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
    /* result 保存待返回云端的动作执行结果。 */
    xiot_action_result_t result =
    {
        0
    };
    result.action.info = params->actions[0].info;
    result.action.arg_cnt = 0;
    result.action.args = NULL;

    /* action 指向当前 OTA 动作。 */
    xiot_action_t *action = &params->actions[0];
    /* v_firminfo 指向固件信息参数。 */
    xiot_prop_val_t *v_firminfo = find_action_piid(action, AC_PIID_FIRM_INFO, XIOT_PROPERTY_TYPE_COMBINATION);
    /* v_did 指向目标设备 DID 参数。 */
    xiot_prop_val_t *v_did = find_action_piid(action, AC_PIID_OTA_DID, XIOT_PROPERTY_TYPE_STRING);

    /* did 保存本机设备标识。 */
    char did[64] =
    {
        0
    };

    /* 子条件：固件信息缺失；子条件：目标设备 DID 缺失。 */
    if (!v_firminfo || !v_did)
    {
        result.status = -1;
    }
    /* 子条件：本机 DID 读取失败；子条件：动作目标 DID 与本机不匹配。 */
    else if (dev_info_get(KV_DEV_DID, did, sizeof(did)) != ESP_OK || strcmp(v_did->s, did) != 0)
    {
        result.status = -1;
        result.description = "did not match";
    }
    /* 参数齐全且 DID 匹配时解析 OTA 参数。 */
    else
    {
        /* ota_param 保存解析后的 OTA 参数。 */
        xiot_ota_param_t ota_param =
        {
            0
        };

        /* OTA 消息解析或校验失败时返回错误。 */
        if (xiot_check_ota_message(v_firminfo->p, &ota_param) != 0)
        {
            result.status = -1;
            result.description = "check ota message error";
        }
        /* 固件类型为整机模型时启动 ESP32 OTA。 */
        else if (strcasecmp(ota_param.type, AC_PIID_FIRMWARE_TYPE_MODEL_STRING) == 0)
        {
            /* 以下任一条件成立即拒绝组合升级：ESP32 OTA 正在运行、US673 OTA 正在运行、
               XMODEM OTA 正在运行、MCU OTA 正在准备或声学测试正在占用录放链路。 */
            if (joyinside_ota_is_running() || iot_us673_ota_is_running() || iot_xmodem_ota_is_running() || s_mcu_preparing ||
                    iot_service_audio_test_active())
            {
                joyinside_log_warn(TAG, "OTA already in progress, reject duplicate action");
                result.status = -1;
                result.description = "ota busy";
            }
            /* 所有互斥业务均空闲时接受整机 OTA。 */
            else
            {
                result.status = 0;
                result.description = "OK";
                iot_ota_set_firm_ver(ota_param.version);
                app_event_post(APP_EVT_OTA_START); /* 刷写前停止有声书 */
                joyinside_ota_start(ota_param.url, iot_ota_state_report, ota_param.md5, NULL);
            }
        }
        /* 固件超出本地容量时采用流式 MCU OTA。 */
        else if (ota_param.fireware_size > MCU_FW_LOCAL_MAX_SIZE)
        {
            /* 以下任一条件成立即拒绝流式 MCU 升级：ESP32 OTA 正在运行、US673 OTA 正在运行、
               XMODEM OTA 正在运行、MCU OTA 正在准备或声学测试正在占用串口与 US673。 */
            if (joyinside_ota_is_running() || iot_us673_ota_is_running() || iot_xmodem_ota_is_running() || s_mcu_preparing ||
                    iot_service_audio_test_active())
            {
                joyinside_log_warn(TAG, "OTA already in progress, reject MCU stream OTA action");
                result.status = -1;
                result.description = "ota busy";
            }
            /* 所有互斥业务均空闲时接受流式 MCU OTA。 */
            else
            {
                result.status = 0;
                result.description = "OK";
                s_mcu_preparing = true;
                app_event_post(APP_EVT_OTA_START); /* 流式升级前停止有声书 */
                /* param 保存供流式 OTA 任务异步使用的参数副本。 */
                xiot_ota_param_t *param = (xiot_ota_param_t *)app_mem_calloc_psram(1, sizeof(*param));

                /* 参数副本分配成功时创建流式 OTA 任务。 */
                if (param)
                {
                    memcpy(param, &ota_param, sizeof(*param));
                    /* spec 描述 MCU 流式 OTA 调度任务。 */
                    app_task_spec_t spec =
                    {
                        .name = "mcu_stream",
                        .fn = mcu_stream_ota_worker,
                        .stack_bytes = APP_TASK_STACK_OTA,
                        .priority = APP_TASK_PRIO_OTA,
                        .core_id = APP_TASK_CORE_ANY,
                        .caps = 0,
                    };
                    /* 流式 OTA 任务创建失败时上报错误并释放参数。 */
                    if (app_task_create(&spec, param, NULL) != ESP_OK)
                    {
                        joyinside_log_err(TAG, "MCU OTA: stream worker task create failed");
                        iot_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_UPDATE_FAILED, 0);
                        mcu_ota_end();
                        app_mem_free(param);
                    }
                }
                /* 参数副本分配失败时结束准备并返回内存不足。 */
                else
                {
                    joyinside_log_err(TAG, "MCU OTA: OOM copying params");
                    mcu_ota_end();
                    result.status = -1;
                    result.description = "OOM";
                }
            }
        }
        /* 固件可存入本地时采用下载后升级流程。 */
        else
        {
            /* 以下任一条件成立即拒绝本地 MCU 升级：ESP32 OTA 正在运行、US673 OTA 正在运行、
               XMODEM OTA 正在运行、MCU OTA 正在准备或声学测试正在占用串口与 US673。 */
            if (joyinside_ota_is_running() || iot_us673_ota_is_running() || iot_xmodem_ota_is_running() || s_mcu_preparing ||
                    iot_service_audio_test_active())
            {
                /* 升级占用时拒绝删除或传输镜像。 */
                joyinside_log_warn(TAG, "OTA already in progress, reject MCU OTA action");
                result.status = -1;
                result.description = "ota busy";
            }
            /* 所有互斥业务均空闲时接受本地 MCU OTA。 */
            else
            {
                result.status = 0;
                result.description = "OK";
                s_mcu_preparing = true;
                app_event_post(APP_EVT_OTA_START); /* 本地升级前停止有声书 */
                /* param 保存供本地 OTA 任务异步使用的参数副本。 */
                xiot_ota_param_t *param = (xiot_ota_param_t *)app_mem_calloc_psram(1, sizeof(*param));

                /* 参数副本分配成功时创建本地 OTA 任务。 */
                if (param)
                {
                    memcpy(param, &ota_param, sizeof(*param));
                    /* file_path 保存本地 MCU 固件下载路径。 */
                    char file_path[IOT_OTA_FIRMWARE_NAME_MAX_LEN] =
                    {
                        0
                    };
                    snprintf(file_path, sizeof(file_path), "%s/%s.bin", DOWNLOAD_FILE_PATH, ota_param.version);
                    strncpy(param->fireware_path, file_path, sizeof(param->fireware_path) - 1);
                    param->fireware_path[sizeof(param->fireware_path) - 1] = '\0';

                    /* spec 描述本地 MCU OTA 下载任务。 */
                    app_task_spec_t spec =
                    {
                        .name = "mcu_ota_dl",
                        .fn = mcu_local_ota_worker,
                        .stack_bytes = APP_TASK_STACK_OTA,
                        .priority = APP_TASK_PRIO_OTA,
                        .core_id = APP_TASK_CORE_ANY,
                        .caps = 0,
                    };
                    /* 本地 OTA 任务创建失败时上报错误并释放参数。 */
                    if (app_task_create(&spec, param, NULL) != ESP_OK)
                    {
                        joyinside_log_err(TAG, "MCU OTA: worker task create failed");
                        iot_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_DOWNLOAD_FAILED, 0);
                        mcu_ota_end();
                        app_mem_free(param);
                    }
                }
                /* 参数副本分配失败时结束准备并返回内存不足。 */
                else
                {
                    joyinside_log_err(TAG, "MCU OTA: OOM copying params");
                    mcu_ota_end();
                    result.status = -1;
                    result.description = "OOM";
                }
            }
        }
    }

    /* reply 保存待发送的动作响应对象。 */
    cJSON *reply = xiot_action_result_iq_create(id, &result, 1);

    /* 响应对象创建成功时发送并释放对象。 */
    if (reply)
    {
        xcp_client_send(client, reply);
        cJSON_Delete(reply);
    }
}

/**
 * @brief 向云端返回空子设备列表。
 * @param[in] client 云端客户端句柄。
 * @param[in] id 请求消息标识。
 * @return 无返回值。
 */
static void reply_empty_children(void *client, const char *id)
{
    /* reply 保存空子设备列表响应对象。 */
    cJSON *reply = xiot_get_children_result_iq_create(id, NULL, 0);
    xcp_client_send(client, reply);
    cJSON_Delete(reply);
}

/**
 * @brief 处理设备解绑消息并触发本机恢复出厂。
 * @param[in] info 云端下发的绑定信息。
 * @return 无返回值。
 */
static void on_dev_unbind(const xiot_message_bind_info_t *info)
{
    /* 校验解绑 DID，仅处理当前设备。 */
    /* did 保存本机设备标识。 */
    char did[64] =
    {
        0
    };
    /* 子条件：本机 DID 读取失败；子条件：解绑消息未携带 DID。 */
    if (dev_info_get(KV_DEV_DID, did, sizeof(did)) != ESP_OK || !info->did)
    {
        return;
    }
    /* 解绑目标 DID 与本机不匹配时忽略消息。 */
    if (strcmp(info->did, did) != 0)
    {
        return;
    }
    /* 解绑后触发恢复出厂并重回蓝牙配网。 */
    joyinside_log_warn(TAG, "xiot device unbind for this DID; triggering factory reset");
    app_event_post(APP_EVT_FACTORY_RESET);
}

/**
 * @brief 将访问密钥派生为设备令牌并写入 Flash。
 * @param[in] access_key 云端返回的访问密钥。
 * @return 无返回值。
 */
static void on_get_access_key(const char *access_key)
{
    /* 子条件：访问密钥指针为空；子条件：访问密钥内容为空。 */
    if (!access_key || !access_key[0])
    {
        joyinside_log_warn(TAG, "get-access-key result empty");
        return;
    }
    /* md5 保存访问密钥的 MD5 摘要。 */
    unsigned char md5[16];

    /* MD5 计算失败时停止生成设备令牌。 */
    if (mbedtls_md5((const unsigned char *)access_key, strlen(access_key), md5) != 0)
    {
        joyinside_log_err(TAG, "device_token md5 failed");
        return;
    }
    /* token 保存派生出的十六进制设备令牌。 */
    char token[33] =
    {
        0
    };
    /* hex 提供摘要字节到小写十六进制字符的映射。 */
    static const char hex[] = "0123456789abcdef";
    /* i 表示当前转换的摘要字节索引。 */
    for (int i = 0; i < 16; i++)
    {
        token[i * 2] = hex[(md5[i] >> 4) & 0x0F];
        token[i * 2 + 1] = hex[md5[i] & 0x0F];
    }
    /* 将小写十六进制 MD5 令牌写入 Flash。 */
    if (dev_info_set(KV_JOYINSIDE_DEVICETOKEN, token, (int)strlen(token)) != ESP_OK)
    {
        joyinside_log_warn(TAG, "Save device_token failed");
        return;
    }
    joyinside_log_info(TAG, "device_token provisioned");
}

/**
 * @brief 每次连上云端都请求访问密钥，用最新密钥重新派生设备令牌。
 * @param[in] client 云端客户端句柄。
 * @return 无返回值。
 *
 * 只在令牌缺失时请求会让旧令牌长期生效：换环境、重新绑定或产线烧同一份镜像后，
 * 旧令牌签出的 JWT 会被云端判为无效且无法自愈，因此这里不做令牌存在性判断。
 */
static void request_access_key(void *client)
{
    /* id 保存访问密钥请求的数据包标识。 */
    char id[21] =
    {
        0
    };
    xcp_client_get_packet_id(client, id);
    /* query 保存访问密钥查询消息对象。 */
    cJSON *query = xiot_get_access_key_query_iq_create(id);

    /* 查询消息创建成功时发送并释放对象。 */
    if (query)
    {
        xcp_client_send(client, query);
        cJSON_Delete(query);
        joyinside_log_info(TAG, "get-access-key query sent");
    }
}

/* 前置声明：启动本次连接的属性上报。 */
static void start_property_report(void);

/**
 * @brief 分派云端入站消息。
 * @param[in] ctx xcp_client 内部上下文，当前未使用。
 * @param[in] msg 已解析的云端消息。
 * @param[in] param xcp_client 句柄，用于发送响应。
 * @return 无返回值。
 */
void iot_msg_dispatch(void *ctx, xiot_cloud_msg_t *msg, void *param)
{
    /* 按消息类型分派属性、动作及云端事件。 */
    (void)ctx;
    joyinside_log_info(TAG, "xiot msg type %d", msg->type);

    switch (msg->type)
    {
    case XIOT_MSG_TYPE_IQ_QUERY_WRITE_PROP:
        iot_spec_prop_write(msg->id, &msg->write_prop);
        break;
    case XIOT_MSG_TYPE_IQ_QUERY_READ_PROP:
        iot_spec_prop_read(msg->id, &msg->read_prop);
        break;
    case XIOT_MSG_TYPE_IQ_QUERY_INVOKE_ACTIONS:
        /* 子条件：至少包含一个动作；子条件：首个动作为 OTA 服务动作。 */
        if (msg->action_invoke.action_cnt >= 1 && msg->action_invoke.actions[0].info.siid == AC_SRV_OTA)
        {
            ota_action_handle(param, msg->id, &msg->action_invoke);
        }
        /* 非 OTA 动作交由物模型处理。 */
        else
        {
            iot_spec_invoke_action(msg->id, &msg->action_invoke);
        }
        break;
    case XIOT_MSG_TYPE_IQ_QUERY_READ_CHILDS:
        reply_empty_children(param, msg->id);
        break;
    case XIOT_MSG_TYPE_MESSAGE_DEV_BIND:
        /* TODO：账户层需要时再将所有者标识写入 Flash。 */
        joyinside_log_info(
                TAG, "xiot device bound (owner=%s)", msg->dev_bind_unbind.ownerId ? msg->dev_bind_unbind.ownerId : "");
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
#define CLOUD_READY_TIMEOUT_S 10

/* 本次连接是否已启动属性上报。 */
static bool s_report_done;
/* 云就绪等待超时定时器句柄。 */
static esp_timer_handle_t s_ready_timeout_timer;

/**
 * @brief 启动本次连接的属性上报。
 * @return 无返回值。
 */
static void start_property_report(void)
{
    /* 确保每次连接仅启动一次属性上报。 */
    if (s_report_done)
    {
        return;
    }
    s_report_done = true;
    /* 云就绪超时定时器存在时停止等待。 */
    if (s_ready_timeout_timer)
    {
        esp_timer_stop(s_ready_timeout_timer); /* 已触发时无副作用 */
    }
    /* client 保存当前云客户端句柄。 */
    void *client = iot_cloud_get_client();
    iot_property_module_notify(client);
    iot_spec_arm_notify_all(10);
}

/**
 * @brief 云就绪超时后兜底启动属性上报。
 * @param[in] arg 定时器回调参数，当前未使用。
 * @return 无返回值。
 */
static void ready_timeout_cb(void *arg)
{
    /* 连接仍有效时兜底启动属性上报。 */
    (void)arg;
    /* 云链路已断开时等待下次连接。 */
    if (!iot_cloud_is_connected())
    {
        return; /* 断链后等待下次连接 */
    }
    joyinside_log_warn(TAG, "cloud-ready not received in %ds, report anyway", CLOUD_READY_TIMEOUT_S);
    start_property_report();
}

/**
 * @brief 创建或重置云就绪超时定时器。
 * @return 无返回值。
 */
static void arm_ready_timeout(void)
{
    /* 定时器尚未创建时先创建一次性定时器。 */
    if (s_ready_timeout_timer == NULL)
    {
        /* args 描述云就绪超时定时器回调及名称。 */
        const esp_timer_create_args_t args =
        {
            .callback = ready_timeout_cb,
            .name = "cloud_ready_to",
        };
        /* 定时器创建失败时立即执行属性上报。 */
        if (esp_timer_create(&args, &s_ready_timeout_timer) != ESP_OK)
        {
            joyinside_log_err(TAG, "create cloud-ready timeout timer failed, report now");
            start_property_report(); /* 创建失败时立即上报 */
            return;
        }
    }
    esp_timer_stop(s_ready_timeout_timer);
    esp_timer_start_once(s_ready_timeout_timer, (uint64_t)CLOUD_READY_TIMEOUT_S * 1000000ULL);
}

/**
 * @brief 处理云客户端连接状态变化。
 * @param[in] param xcp_client 句柄。
 * @param[in] is_connect 非零表示已连接，零表示已断开。
 * @return 无返回值。
 */
void iot_connect_cb(void *param, int is_connect)
{
    /* 更新连接状态并处理连接或断开流程。 */
    iot_cloud_set_connected(is_connect != 0);
    /* 链路连接成功时启动云就绪等待并发布连接事件。 */
    if (is_connect)
    {
        joyinside_log_info(TAG, "xiot control cloud connected");
        /* 等待云端就绪或超时后上报。 */
        s_report_done = false;
        arm_ready_timeout();
        /* 获取访问密钥以生成 AI 云设备令牌。 */
        request_access_key(param);
        app_event_post(APP_EVT_IOT_CLOUD_CONNECTED);
    }
    /* 链路断开时停止等待并发布断开事件。 */
    else
    {
        joyinside_log_warn(TAG, "xiot control cloud disconnected (xcp_client will retry)");
        /* 云就绪定时器存在时停止断链后的超时回调。 */
        if (s_ready_timeout_timer)
        {
            esp_timer_stop(s_ready_timeout_timer);
        }
        s_report_done = false;
        app_event_post(APP_EVT_IOT_CLOUD_DISCONNECTED);
    }
}
