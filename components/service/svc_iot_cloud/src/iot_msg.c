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
/* 提供 joyinside_calculate_file_crc32，本地 MCU 固件下载后校验用。 */
#include "xmodem.h"
#include "esp_timer.h"

/* ========================== iot_msg 框架卡 ==========================
 * 职责：xiot 控制链路的两条回调——云端消息分派、连接状态处理，外加云就绪后的属性上报。
 *
 *   来源（入口 3）             关键链路（本文件）                          去向（出口 3 类）
 * ① 消息回调 ──► iot_msg_dispatch ─┬─► 物模型属性读写 ───────────────► 物模型
 *                                  ├─► on_action_invoke ─► ota_action_handle ─► 三类 OTA
 *                                  ├─► on_dev_unbind ────────────────► 事件总线（恢复出厂）
 *                                  ├─► on_get_access_key ────────────► 写 Flash（设备令牌）
 *                                  └─► on_cloud_ready ─► start_property_report ─► 属性上报
 * ② 连接回调 ──► iot_connect_cb ─┬─[已连上]─► request_access_key ───► 云端（要访问密钥）
 *                                ├─[已连上]─► arm_ready_timeout ─────► 超时兜底
 *                                └─[已断开]─► 事件总线
 * ③ 就绪超时 ──► ready_timeout_cb ─► start_property_report ──────────► 属性上报
 *
 * [已连上] is_connect != 0
 * 时序：连接 ─► 要访问密钥 ─► 派生设备令牌写 Flash ─► 等云就绪 ─[10 秒没等到]─► 兜底上报
 * 注：①②两条回调都在 xcp_client 工作线程里跑，不在事件泵任务里，所以这里不做长耗时等待。
 * 文件职责：OTA 参数解析与状态上报在 iot_ota.c | 物模型属性与动作在 iot_spec.c
 * =================================================================== */

/* 消息分派目录里的处理函数，顺序与 iot_msg_dispatch 的 case 顺序一致。 */
static void on_action_invoke(void *client, const char *id, xiot_query_action_params_t *params);
static void reply_empty_children(void *client, const char *id);
static void on_dev_bind(const xiot_message_bind_info_t *info);
static void on_dev_unbind(const xiot_message_bind_info_t *info);
static void on_get_access_key(const char *access_key);
static void on_timestamp_result(void);
static void on_cloud_ready(void);
/* 后台任务与定时器回调，被任务目录和 iot_connect_cb 引用。 */
static void mcu_stream_ota_worker(void *arg);
static void mcu_local_ota_worker(void *arg);
static void ready_timeout_cb(void *arg);
static void start_property_report(void);

/* 消息分派目录：消息类型 → 处理函数 → 这个分支做什么。
 *   XIOT_MSG_TYPE_IQ_QUERY_WRITE_PROP      → 物模型（iot_spec_prop_write）  写属性
 *   XIOT_MSG_TYPE_IQ_QUERY_READ_PROP       → 物模型（iot_spec_prop_read）   读属性
 *   XIOT_MSG_TYPE_IQ_QUERY_INVOKE_ACTIONS  → on_action_invoke              OTA 动作或物模型动作
 *   XIOT_MSG_TYPE_IQ_QUERY_READ_CHILDS     → reply_empty_children          回空子设备列表
 *   XIOT_MSG_TYPE_MESSAGE_DEV_BIND         → on_dev_bind                   绑定只记日志
 *   XIOT_MSG_TYPE_MESSAGE_DEV_UNBIND       → on_dev_unbind                 解绑后恢复出厂
 *   XIOT_MSG_TYPE_IQ_RESULT_GET_ACCESS_KEY → on_get_access_key             派生设备令牌
 *   XIOT_MSG_TYPE_IQ_RESULT_GET_TIMESTAMP  → on_timestamp_result           时间同步结果不用
 *   XIOT_MSG_TYPE_MESSAGE_CLOUD_READY      → on_cloud_ready                开始上报属性
 */

/* 任务目录：两个一次性 OTA 作业，由 ota_action_dispatch → ota_start_mcu_*_ota → ota_spawn_* 创建。 */

/* MCU 流式 OTA 调度任务：大固件边下载边透传给外部主机。 */
static const app_task_spec_t k_mcu_stream_task_spec =
{
    .name = "mcu_stream",
    .fn = mcu_stream_ota_worker,
    .stack_bytes = APP_TASK_STACK_OTA,
    .priority = APP_TASK_PRIO_OTA,
    .core_id = APP_TASK_CORE_ANY,
    .caps = 0,
};

/* MCU 本地 OTA 下载任务：固件下载到 /mcu 校验后再桥接。 */
static const app_task_spec_t k_mcu_local_task_spec =
{
    .name = "mcu_ota_dl",
    .fn = mcu_local_ota_worker,
    .stack_bytes = APP_TASK_STACK_OTA,
    .priority = APP_TASK_PRIO_OTA,
    .core_id = APP_TASK_CORE_ANY,
    .caps = 0,
};

/* 连上云端后最多等多久收到 READY 消息，单位秒；超时就自己先报属性。 */
#define CLOUD_READY_TIMEOUT_S                    10
/* esp_timer 的时间单位是微秒。 */
#define US_PER_SECOND                            1000000ULL

static const char        *TAG = "iot_msg";       /* 云消息模块日志标签。 */
static volatile bool      s_mcu_preparing;       /* MCU OTA 已受理、正在准备参数。 */
static bool               s_report_done;         /* 本次连接是否已上报过属性。 */
static esp_timer_handle_t s_ready_timeout_timer; /* 云就绪超时定时器，未建为 NULL。 */

/* ---------------------------- 工具小动作 ---------------------------- */

/**
 * @brief 结束 MCU OTA 准备阶段并发布结束事件。
 * @return 无返回值。
 */
static void mcu_ota_end(void)
{
    s_mcu_preparing = false;
    app_event_post(APP_EVT_MCU_OTA_END);
}

/* 判断是否有升级或声学测试正占着升级通道和录放链路。 */
static bool is_ota_busy(void)
{
    /* ESP32 整机、US673、外部 MCU 三类升级，加声学测试，两两互斥。 */
    return joyinside_ota_is_running() || iot_us673_ota_is_running()
           || iot_xmodem_ota_is_running() || s_mcu_preparing
           || iot_service_audio_test_active();
}

/* 把动作结果记成"已有升级在跑"，拒绝本次 OTA 动作。 */
static void ota_mark_busy(xiot_action_result_t *result)
{
    result->status = -1;
    result->description = "ota busy";
}

/* 参数副本申请失败：结束准备阶段，并给云端回内存不足。 */
static void ota_fail_no_memory(xiot_action_result_t *result)
{
    joyinside_log_err(TAG, "MCU OTA: OOM copying params");
    mcu_ota_end();
    result->status = -1;
    result->description = "OOM";
}

/* 复制一份 OTA 参数给后台任务用；释放由后台任务负责。 */
static xiot_ota_param_t *ota_copy_param(const xiot_ota_param_t *src)
{
    /* copy 是后台任务独占的参数副本。 */
    xiot_ota_param_t *copy = (xiot_ota_param_t *)app_mem_calloc_psram(1, sizeof(*copy));

    /* 申请失败时由调用方给云端回内存不足。 */
    if (!copy)
    {
        return NULL;
    }
    memcpy(copy, src, sizeof(*copy));
    return copy;
}

/* 生成本地固件的保存路径：下载目录 + 版本号.bin。 */
static void ota_fill_local_firmware_path(xiot_ota_param_t *param)
{
    /* file_path 是拼好的相对路径，最长 IOT_OTA_FIRMWARE_NAME_MAX_LEN 字节。 */
    char file_path[IOT_OTA_FIRMWARE_NAME_MAX_LEN] = { 0 };

    snprintf(file_path, sizeof(file_path), "%s/%s.bin", DOWNLOAD_FILE_PATH, param->version);
    strncpy(param->fireware_path, file_path, sizeof(param->fireware_path) - 1);
    param->fireware_path[sizeof(param->fireware_path) - 1] = '\0';
}

/* 创建流式 MCU OTA 任务；建不起来时上报失败并释放参数。 */
static void ota_spawn_mcu_stream_task(xiot_ota_param_t *param)
{
    /* 前置条件：任务创建成功，参数交给任务后不再由这里释放。 */
    if (app_task_create(&k_mcu_stream_task_spec, param, NULL) == ESP_OK)
    {
        return;
    }
    joyinside_log_err(TAG, "MCU OTA: stream worker task create failed");
    iot_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_UPDATE_FAILED, 0);
    mcu_ota_end();
    app_mem_free(param);
}

/* 创建本地 MCU OTA 下载任务；建不起来时上报失败并释放参数。 */
static void ota_spawn_mcu_local_task(xiot_ota_param_t *param)
{
    /* 前置条件：任务创建成功，参数交给任务后不再由这里释放。 */
    if (app_task_create(&k_mcu_local_task_spec, param, NULL) == ESP_OK)
    {
        return;
    }
    joyinside_log_err(TAG, "MCU OTA: worker task create failed");
    iot_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_DOWNLOAD_FAILED, 0);
    mcu_ota_end();
    app_mem_free(param);
}

/* 把动作处理结果发给云端，再释放消息对象。 */
static void ota_action_reply(void *client, const char *id, xiot_action_result_t *result)
{
    /* reply 是待发送的动作响应消息。 */
    cJSON *reply = xiot_action_result_iq_create(id, result, 1);

    if (!reply)
    {
        return;
    }
    xcp_client_send(client, reply);
    cJSON_Delete(reply);
}

/* ---------------------------- 业务步骤 ---------------------------- */

/**
 * @brief 按 PIID 查找并校验动作参数值。
 * @param[in] action 待检索的动作参数集合。
 * @param[in] piid 目标参数标识。
 * @param[in] type 目标参数类型。
 * @return 匹配的参数值；未找到或校验失败时返回 NULL。
 */
static xiot_prop_val_t *find_action_piid(xiot_action_t *action, int piid, int type)
{
    /* i 是当前遍历的动作参数下标。 */
    for (int i = 0; i < action->arg_cnt; i++)
    {
        /* arg 指向当前正在校验的动作参数。 */
        xiot_prop_arg_t *arg = action->args + i;

        /* 参数标识对不上就继续找下一个。 */
        if (arg->info.piid != piid)
        {
            continue;
        }
        if (arg->val_cnt <= 0)
        {
            joyinside_log_err(TAG, "action piid(%d) val_cnt=%d", piid, arg->val_cnt);
            return NULL;
        }
        if (arg->vals->type != type)
        {
            joyinside_log_err(TAG, "action piid(%d) type=%d != %d", piid, arg->vals->type, type);
            return NULL;
        }
        return arg->vals;
    }
    return NULL;
}

/* ESP32 整机升级：记住版本号、停掉有声书，再交给 joyinside_ota。 */
static void ota_start_esp32_ota(xiot_ota_param_t *ota_param, xiot_action_result_t *result)
{
    /* 前置条件：已有升级或声学测试在跑，不接受第二个。 */
    if (is_ota_busy())
    {
        joyinside_log_warn(TAG, "OTA already in progress, reject duplicate action");
        ota_mark_busy(result);
        return;
    }
    result->status = 0;
    result->description = "OK";
    iot_ota_set_firm_ver(ota_param->version);
    app_event_post(APP_EVT_OTA_START); /* 刷写前停掉有声书 */
    joyinside_ota_start(ota_param->url, iot_ota_state_report, ota_param->md5, NULL);
}

/* 大固件流式升级：后台任务边下边刷外部 MCU，不落本地 Flash。 */
static void ota_start_mcu_stream_ota(xiot_ota_param_t *ota_param, xiot_action_result_t *result)
{
    /* 前置条件：已有升级或声学测试在跑，不接受第二个。 */
    if (is_ota_busy())
    {
        joyinside_log_warn(TAG, "OTA already in progress, reject MCU stream OTA action");
        ota_mark_busy(result);
        return;
    }
    result->status = 0;
    result->description = "OK";
    s_mcu_preparing = true;
    app_event_post(APP_EVT_OTA_START); /* 流式升级前停掉有声书 */

    /* 参数副本交给后台任务；申请不到时直接结束准备阶段。 */
    xiot_ota_param_t *param = ota_copy_param(ota_param);

    if (!param)
    {
        ota_fail_no_memory(result);
        return;
    }
    ota_spawn_mcu_stream_task(param);
}

/* 小固件本地升级：后台任务先下载校验，再桥接给外部 MCU。 */
static void ota_start_mcu_local_ota(xiot_ota_param_t *ota_param, xiot_action_result_t *result)
{
    /* 前置条件：已有升级或声学测试在跑，不接受第二个。 */
    if (is_ota_busy())
    {
        joyinside_log_warn(TAG, "OTA already in progress, reject MCU OTA action");
        ota_mark_busy(result);
        return;
    }
    result->status = 0;
    result->description = "OK";
    s_mcu_preparing = true;
    app_event_post(APP_EVT_OTA_START); /* 本地升级前停掉有声书 */

    /* 参数副本交给后台任务；申请不到时直接结束准备阶段。 */
    xiot_ota_param_t *param = ota_copy_param(ota_param);

    if (!param)
    {
        ota_fail_no_memory(result);
        return;
    }
    ota_fill_local_firmware_path(param);
    ota_spawn_mcu_local_task(param);
}

/* 按固件类型和大小选升级方式：整机模型走 ESP32，超出本地容量走流式，其余走本地。 */
static void ota_start_by_firmware_type(xiot_ota_param_t *ota_param, xiot_action_result_t *result)
{
    if (strcasecmp(ota_param->type, AC_PIID_FIRMWARE_TYPE_MODEL_STRING) == 0)
    {
        ota_start_esp32_ota(ota_param, result);
        return;
    }
    if (ota_param->fireware_size > MCU_FW_LOCAL_MAX_SIZE)
    {
        ota_start_mcu_stream_ota(ota_param, result);
        return;
    }
    ota_start_mcu_local_ota(ota_param, result);
}

/* 校验动作里的固件信息与目标 DID，通过后按固件类型选升级方式。 */
static void ota_action_dispatch(xiot_action_result_t *result, xiot_action_t *action)
{
    /* v_firminfo 是固件信息参数，v_did 是动作目标 DID 参数。 */
    xiot_prop_val_t *v_firminfo = find_action_piid(action, AC_PIID_FIRM_INFO, XIOT_PROPERTY_TYPE_COMBINATION);
    xiot_prop_val_t *v_did = find_action_piid(action, AC_PIID_OTA_DID, XIOT_PROPERTY_TYPE_STRING);
    /* did 保存本机设备标识，用来判断这条动作是不是发给本机的。 */
    char did[DEV_DID_MAX_LEN] = { 0 };

    /* 前置条件：固件信息或目标 DID 缺失，判断不了升级对象。 */
    if (!v_firminfo || !v_did)
    {
        result->status = -1;
        return;
    }
    /* 前置条件：本机 DID 读不到，或这条动作不是发给本机的。 */
    if (dev_info_get(KV_DEV_DID, did, sizeof(did)) != ESP_OK || strcmp(v_did->s, did) != 0)
    {
        result->status = -1;
        result->description = "did not match";
        return;
    }

    /* 第 1 步：从组合属性里解析出 OTA 参数。 */
    xiot_ota_param_t ota_param = { 0 };

    if (xiot_check_ota_message(v_firminfo->p, &ota_param) != 0)
    {
        result->status = -1;
        result->description = "check ota message error";
        return;
    }

    /* 第 2 步：按固件类型和大小发起对应升级。 */
    ota_start_by_firmware_type(&ota_param, result);
}

/* 每次连上云端都要一份新的访问密钥，这样换环境或重新绑定后设备令牌能自己恢复。 */
static void request_access_key(void *client)
{
    /* id 是访问密钥请求的消息标识。 */
    char id[IOT_PACKET_ID_MAX] = { 0 };

    xcp_client_get_packet_id(client, id);

    /* query 是访问密钥查询消息，发完即释放。 */
    cJSON *query = xiot_get_access_key_query_iq_create(id);

    if (query)
    {
        xcp_client_send(client, query);
        cJSON_Delete(query);
        joyinside_log_info(TAG, "get-access-key query sent");
    }
}

/**
 * @brief 启动本次连接的属性上报。
 * @return 无返回值。
 */
static void start_property_report(void)
{
    /* 前置条件：本次连接已经报过，重复调用直接返回。 */
    if (s_report_done)
    {
        return;
    }
    s_report_done = true;

    /* 就绪消息来了就不用再等超时。 */
    if (s_ready_timeout_timer)
    {
        esp_timer_stop(s_ready_timeout_timer); /* 超时没触发时停止无副作用 */
    }

    /* client 是当前云客户端句柄，属性上报都走它。 */
    void *client = iot_cloud_get_client();

    iot_property_module_notify(client);
    iot_spec_arm_notify_all(10);
}

/* 创建（第一次）或重启云就绪超时定时器。 */
static void arm_ready_timeout(void)
{
    /* 定时器还没建过时先创建；建过就直接重启。 */
    if (s_ready_timeout_timer == NULL)
    {
        /* args 描述云就绪超时定时器。 */
        const esp_timer_create_args_t args =
        {
            .callback = ready_timeout_cb,
            .name = "cloud_ready_to",
        };

        /* 定时器建不起来时改成立刻上报，不让属性永远发不出去。 */
        if (esp_timer_create(&args, &s_ready_timeout_timer) != ESP_OK)
        {
            joyinside_log_err(TAG, "create cloud-ready timeout timer failed, report now");
            start_property_report();
            return;
        }
    }
    esp_timer_stop(s_ready_timeout_timer);
    esp_timer_start_once(s_ready_timeout_timer, (uint64_t)CLOUD_READY_TIMEOUT_S * US_PER_SECOND);
}

/* ---------------------------- 事件处理 ---------------------------- */

/**
 * @brief 处理云端 OTA 动作并按固件类型启动对应升级流程。
 * @param[in] client 云端客户端句柄，用于发送动作响应。
 * @param[in] id 动作消息标识，用于关联响应。
 * @param[in] params OTA 动作参数集合。
 * @return 无返回值；处理结果通过云端动作响应发送。
 */
static void ota_action_handle(void *client, const char *id, xiot_query_action_params_t *params)
{
    /* result 保存待回云端的动作结果，先按入参把动作信息填好。 */
    xiot_action_result_t result = { 0 };

    result.action.info = params->actions[0].info;
    result.action.arg_cnt = 0;
    result.action.args = NULL;

    /* 第 1 步：校验参数并启动对应升级；第 2 步：把结果发回云端。 */
    ota_action_dispatch(&result, &params->actions[0]);
    ota_action_reply(client, id, &result);
}

/* 服务动作里只有 OTA 由本文件处理，其余一并交给物模型。 */
static void on_action_invoke(void *client, const char *id, xiot_query_action_params_t *params)
{
    /* 列表可能为空，先挡住再取首个动作；只有 OTA 服务的动作由本文件处理。 */
    bool is_ota_action = params->action_cnt >= 1 && params->actions[0].info.siid == AC_SRV_OTA;

    if (is_ota_action)
    {
        ota_action_handle(client, id, params);
        return;
    }
    iot_spec_invoke_action(id, params);
}

/**
 * @brief 向云端返回空子设备列表。
 * @param[in] client 云端客户端句柄。
 * @param[in] id 请求消息标识。
 * @return 无返回值。
 */
static void reply_empty_children(void *client, const char *id)
{
    /* reply 是空子设备列表响应消息，发完即释放。 */
    cJSON *reply = xiot_get_children_result_iq_create(id, NULL, 0);

    xcp_client_send(client, reply);
    cJSON_Delete(reply);
}

/* 绑定消息只记日志：账户层需要时再把所有者标识写进 Flash。 */
static void on_dev_bind(const xiot_message_bind_info_t *info)
{
    /* owner 是云端给出的账户所有者标识，可能为空。 */
    const char *owner = info->ownerId ? info->ownerId : "";

    joyinside_log_info(TAG, "xiot device bound (owner=%s)", owner);
}

/**
 * @brief 处理设备解绑消息并触发本机恢复出厂。
 * @param[in] info 云端下发的绑定信息。
 * @return 无返回值。
 */
static void on_dev_unbind(const xiot_message_bind_info_t *info)
{
    /* did 保存本机设备标识，用来判断解绑的是不是本机。 */
    char did[DEV_DID_MAX_LEN] = { 0 };

    /* 前置条件：本机 DID 读不到，或消息里没带 DID。 */
    if (dev_info_get(KV_DEV_DID, did, sizeof(did)) != ESP_OK || !info->did)
    {
        return;
    }
    /* 前置条件：解绑的不是本机，忽略。 */
    if (strcmp(info->did, did) != 0)
    {
        return;
    }
    joyinside_log_warn(TAG, "xiot device unbind for this DID; triggering factory reset");
    app_event_post(APP_EVT_FACTORY_RESET);
}

/* 把 16 字节 MD5 摘要转成 32 位小写十六进制令牌，末尾补 '\0'。 */
static void md5_to_hex_token(const unsigned char md5[IOT_MD5_DIGEST_BYTES], char token[IOT_MD5_HEX_MAX_LEN])
{
    /* hex 是摘要半字节到小写十六进制字符的映射表。 */
    static const char hex[] = "0123456789abcdef";

    /* i 是当前转换的摘要字节下标。 */
    for (int i = 0; i < IOT_MD5_DIGEST_BYTES; i++)
    {
        token[i * 2] = hex[(md5[i] >> 4) & 0x0F];
        token[i * 2 + 1] = hex[md5[i] & 0x0F];
    }
}

/**
 * @brief 将访问密钥派生为设备令牌并写入 Flash。
 * @param[in] access_key 云端返回的访问密钥。
 * @return 无返回值。
 */
static void on_get_access_key(const char *access_key)
{
    /* token 保存派生出的 32 位小写十六进制设备令牌。 */
    char token[IOT_MD5_HEX_MAX_LEN] = { 0 };
    /* md5 保存访问密钥的 MD5 摘要。 */
    unsigned char md5[IOT_MD5_DIGEST_BYTES];

    /* 前置条件：云端没给访问密钥。 */
    if (!access_key || !access_key[0])
    {
        joyinside_log_warn(TAG, "get-access-key result empty");
        return;
    }
    /* 前置条件：摘要算不出来，派生不了令牌。 */
    if (mbedtls_md5((const unsigned char *)access_key, strlen(access_key), md5) != 0)
    {
        joyinside_log_err(TAG, "device_token md5 failed");
        return;
    }

    /* 第 1 步：摘要转成令牌文本；第 2 步：写进 Flash 供签发 JWT 用。 */
    md5_to_hex_token(md5, token);
    if (dev_info_set(KV_JOYINSIDE_DEVICETOKEN, token, (int)strlen(token)) != ESP_OK)
    {
        joyinside_log_warn(TAG, "Save device_token failed");
        return;
    }
    joyinside_log_info(TAG, "device_token provisioned");
}

/* 时间同步结果目前不用：设备时间来自蓝牙或 AT 通道。 */
static void on_timestamp_result(void)
{
    joyinside_log_info(TAG, "xiot timestamp result received (not consumed)");
}

/* 云端初始化就绪：马上开始上报属性，不用再等超时兜底。 */
static void on_cloud_ready(void)
{
    joyinside_log_info(TAG, "cloud init ready, start property report");
    start_property_report();
}

/**
 * @brief 云就绪超时后兜底启动属性上报。
 * @param[in] arg 定时器回调参数，当前未使用。
 * @return 无返回值。
 */
static void ready_timeout_cb(void *arg)
{
    (void)arg;

    /* 前置条件：链路已经断了，等下次连接再报。 */
    if (!iot_cloud_is_connected())
    {
        return;
    }
    joyinside_log_warn(TAG, "cloud-ready not received in %ds, report anyway", CLOUD_READY_TIMEOUT_S);
    start_property_report();
}

/* ---------------------------- 后台任务 ---------------------------- */

/* 删除上一次 MCU OTA 留下的固件文件，避免 /mcu 被旧镜像占满。 */
static void mcu_local_remove_old_firmware(void)
{
    /* last 是从 Flash 读出的上一次 MCU OTA 参数。 */
    xiot_ota_param_t last = { 0 };

    /* 前置条件：没有旧参数记录，或记录里没有固件路径。 */
    if (dev_info_get(KV_MCU_OTA_PARAMS, (char *)&last, sizeof(last)) != ESP_OK
        || last.fireware_path[0] == '\0')
    {
        return;
    }
    spiffs_delete_if_exist(last.fireware_path);
}

/* 下载固件并算 CRC32；任一步失败都在这里上报原因，返回 false。 */
static bool mcu_firmware_prepare(xiot_ota_param_t *param)
{
    if (file_download(param->url, param->fireware_path, (int)param->fireware_size, param->md5) != 0)
    {
        joyinside_log_err(TAG, "MCU firmware download failed");
        iot_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_DOWNLOAD_FAILED, 0);
        return false;
    }
    if (joyinside_calculate_file_crc32(param->fireware_path, param->fireware_size, &param->crc32) != 0)
    {
        joyinside_log_err(TAG, "MCU firmware crc32 failed");
        iot_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_VERFICATION_FAILED, 0);
        return false;
    }
    return true;
}

/* 清准备标记并删除本任务。 */
static void mcu_ota_task_exit(void)
{
    s_mcu_preparing = false;
    vTaskDelete(NULL);
}

/* 清准备标记、释放参数并删除本任务。 */
static void mcu_ota_worker_exit(xiot_ota_param_t *param)
{
    s_mcu_preparing = false;
    app_mem_free(param);
    vTaskDelete(NULL);
}

/**
 * @brief 下载并校验本地 MCU 固件，再启动协议桥接升级。
 * @param[in] arg 指向待处理的 MCU OTA 参数。
 * @return 无返回值；任务完成后自行删除。
 */
static void mcu_local_ota_worker(void *arg)
{
    /* param 是本任务负责处理的 MCU OTA 参数，最终由桥接层或本任务释放。 */
    xiot_ota_param_t *param = (xiot_ota_param_t *)arg;

    /* 第 1 步：删掉上一轮留下的固件文件。 */
    mcu_local_remove_old_firmware();

    /* 第 2 步：下载并校验固件；失败时原因已在本步上报过。 */
    if (!mcu_firmware_prepare(param))
    {
        mcu_ota_end();
        mcu_ota_worker_exit(param);
        return;
    }

    /* 第 3 步：参数写进 Flash，写失败只记日志，仍照原流程继续升级。 */
    if (dev_info_set(KV_MCU_OTA_PARAMS, param, sizeof(*param)) != ESP_OK)
    {
        joyinside_log_err(TAG, "MCU OTA: write params to Flash failed");
    }
    joyinside_log_info(TAG, "MCU OTA: version=%s crc32=0x%08X", param->version, (unsigned)param->crc32);

    /* 第 4 步：启动协议桥接；接受后参数归桥接层释放，本任务不再碰。 */
    if (iot_xmodem_ota_start_at_protocol(param) == 0)
    {
        mcu_ota_task_exit();
        return;
    }
    joyinside_log_err(TAG, "MCU OTA: start_at_protocol failed");
    iot_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_UPDATE_FAILED, 0);
    mcu_ota_end();
    mcu_ota_worker_exit(param);
}

/**
 * @brief 在云工作线程外启动 MCU 流式 OTA 会话。
 * @param[in] arg 指向待处理的 MCU OTA 参数。
 * @return 无返回值；任务完成后自行删除。
 */
static void mcu_stream_ota_worker(void *arg)
{
    /* param 是流式升级参数，起始失败时由本任务释放。 */
    xiot_ota_param_t *param = (xiot_ota_param_t *)arg;

    /* 前置条件：流式会话起不来，上报失败并释放参数。 */
    if (iot_xmodem_ota_stream_start(param) != 0)
    {
        joyinside_log_err(TAG, "MCU stream OTA start failed");
        iot_ota_state_report(NULL, OTA_STATE_FAIL, OTA_STATE_RESULT_UPDATE_FAILED, 0);
        mcu_ota_end();
        app_mem_free(param);
        mcu_ota_task_exit();
        return;
    }
    /* 起得来时参数归流式下载任务释放，本任务只收尾。 */
    mcu_ota_task_exit();
}

/* ---------------------------- 对外 API ---------------------------- */

/**
 * @brief 分派云端入站消息。
 * @param[in] ctx xcp_client 内部上下文，当前未使用。
 * @param[in] msg 已解析的云端消息。
 * @param[in] param xcp_client 句柄，用于发送响应。
 * @return 无返回值。
 */
void iot_msg_dispatch(void *ctx, xiot_cloud_msg_t *msg, void *param)
{
    (void)ctx;
    joyinside_log_info(TAG, "xiot msg type %d", msg->type);

    /* 按消息类型分派，case 顺序与文件顶部的分派目录一致。 */
    switch (msg->type)
    {
    case XIOT_MSG_TYPE_IQ_QUERY_WRITE_PROP:
        iot_spec_prop_write(msg->id, &msg->write_prop);
        break;
    case XIOT_MSG_TYPE_IQ_QUERY_READ_PROP:
        iot_spec_prop_read(msg->id, &msg->read_prop);
        break;
    case XIOT_MSG_TYPE_IQ_QUERY_INVOKE_ACTIONS:
        on_action_invoke(param, msg->id, &msg->action_invoke);
        break;
    case XIOT_MSG_TYPE_IQ_QUERY_READ_CHILDS:
        reply_empty_children(param, msg->id);
        break;
    case XIOT_MSG_TYPE_MESSAGE_DEV_BIND:
        on_dev_bind(&msg->dev_bind_unbind);
        break;
    case XIOT_MSG_TYPE_MESSAGE_DEV_UNBIND:
        on_dev_unbind(&msg->dev_bind_unbind);
        break;
    case XIOT_MSG_TYPE_IQ_RESULT_GET_ACCESS_KEY:
        on_get_access_key(msg->get_key.access_key);
        break;
    case XIOT_MSG_TYPE_IQ_RESULT_GET_TIMESTAMP:
        on_timestamp_result();
        break;
    case XIOT_MSG_TYPE_MESSAGE_CLOUD_READY:
        on_cloud_ready();
        break;
    default:
        joyinside_log_debug(TAG, "xiot msg type %d not handled", msg->type);
        break;
    }
}

/**
 * @brief 处理云客户端连接状态变化。
 * @param[in] param xcp_client 句柄。
 * @param[in] is_connect 非零表示已连接，零表示已断开。
 * @return 无返回值。
 */
void iot_connect_cb(void *param, int is_connect)
{
    iot_cloud_set_connected(is_connect != 0);

    /* 连上了：重置上报标记、挂超时、要新密钥，再通知事件总线。 */
    if (is_connect)
    {
        joyinside_log_info(TAG, "xiot control cloud connected");
        s_report_done = false;
        arm_ready_timeout();
        request_access_key(param);
        app_event_post(APP_EVT_IOT_CLOUD_CONNECTED);
        return;
    }
    /* 断开了：停掉超时兜底，等下次连接再报。 */
    joyinside_log_warn(TAG, "xiot control cloud disconnected (xcp_client will retry)");
    if (s_ready_timeout_timer)
    {
        esp_timer_stop(s_ready_timeout_timer);
    }
    s_report_done = false;
    app_event_post(APP_EVT_IOT_CLOUD_DISCONNECTED);
}
