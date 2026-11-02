#include "iot_ota.h"

#include <string.h>

#include "joyinside_log.h"

#include "svc_dev_info.h"
#include "xcp_client.h"
#include "xiot_protocol.h"
#include "iot_cloud.h"
#include "object_model.h"

/* ========================== iot_ota 框架卡 ==========================
 * 职责：把 OTA 进度和结果报给云端，并把云端下发的 FIRM_INFO 属性解析成升级参数。
 *
 *   来源（入口 3）                           去向（出口 2）
 * ① joyinside_ota 回调 ─► iot_ota_state_report ─► xcp_client 发 AC_SRV_OTA 事件
 * ② iot_msg 动作参数 ──► xiot_check_ota_message ─► 填好 xiot_ota_param_t 交回调用方
 * ③ iot_msg 受理动作 ──► iot_ota_set_firm_ver ──► 存在本文件，成功事件里带上
 *
 * 时序：受理 ─► 进度事件 ×N ─► 成功事件（带版本号）或 失败事件（带结果码）
 * 文件职责：事件组装在本文件 | 参数载体定义在 iot_ota.h | 上报触发方在 OTA 各实现
 * =================================================================== */

/* 上报成功事件时携带的固件版本最长字节数。 */
#define IOT_OTA_FIRM_VER_MAX                    40
/* 事件上报的固定属性个数：设备 DID + 一条状态相关值。 */
#define OTA_REPORT_ARG_COUNT                    2
/* 包标识缓冲区长度，够放下 xcp_client 生成的标识。 */
#define OTA_PACKET_ID_MAX_LEN                   21
/* 设备标识缓冲区长度，够放下 xcp_client 要求的 DID 字符串。 */
#define OTA_DID_MAX_LEN                         64

/* 保存待上报的固件版本；成功事件用它告诉云端升到了哪个版本。 */
static char s_firm_ver[IOT_OTA_FIRM_VER_MAX];

/* 日志模块标签。 */
static const char *TAG = "iot_ota";

/* 一次 OTA 状态上报要用的内容：两条属性、两条值，以及由状态决定的事件标识。 */
typedef struct
{
    xiot_prop_arg_t args[OTA_REPORT_ARG_COUNT]; /* 事件属性：设备 DID、状态相关值。 */
    xiot_prop_val_t vals[OTA_REPORT_ARG_COUNT]; /* 上面两条属性的值。 */
    int             eiid;                       /* 事件标识，由 OTA 状态决定。 */
} ota_report_t;

/* ---------------------------- 工具小动作 ---------------------------- */

/* 把字符串属性复制进目标缓冲并补 '\0'；类型不对时记日志返回 -1。 */
static int ota_copy_string_field(const xiot_prop_val_t *val, char *dst, size_t dst_len,
                                 int piid, const char *field_name)
{
    /* 前置条件：属性类型不是字符串。 */
    if (val->type != XIOT_PROPERTY_TYPE_STRING)
    {
        joyinside_log_err(TAG, "piid(%d) %s not string (%d)", piid, field_name, val->type);
        return -1;
    }
    strncpy(dst, val->s, dst_len - 1);
    dst[dst_len - 1] = '\0';
    return 0;
}

/* ---------------------------- 业务步骤 ---------------------------- */

/* 把一个 FIRM_INFO 属性写进对应参数；认不出的属性直接跳过。 */
static int ota_parse_property(int piid, const xiot_prop_val_t *val, xiot_ota_param_t *param)
{
    if (piid == AC_PIID_UPDATE_FIRM)
    {
        return ota_copy_string_field(val, param->version, sizeof(param->version), piid, "firm_ver");
    }
    /* 故意丢掉返回值：MD5 类型不对只该记日志，不能让整份 OTA 参数作废。 */
    if (piid == AC_PIID_MD5)
    {
        ota_copy_string_field(val, param->md5, sizeof(param->md5), piid, "md5");
        return 0;
    }
    if (piid == AC_PIID_URL)
    {
        return ota_copy_string_field(val, param->url, sizeof(param->url), piid, "url");
    }
    if (piid == AC_PIID_FIRMWARE_TYPE)
    {
        return ota_copy_string_field(val, param->type, sizeof(param->type), piid, "type");
    }
    if (piid == AC_PIID_FILE_SIZE)
    {
        /* 前置条件：固件大小不是 32 位整数。 */
        if (val->type != XIOT_PROPERTY_TYPE_INT32)
        {
            joyinside_log_err(TAG, "piid(%d) size not int32 (%d)", piid, val->type);
            return -1;
        }
        param->fireware_size = (uint32_t)val->i;
        return 0;
    }
    if (piid == AC_PIID_SHA256)
    {
        return ota_copy_string_field(val, param->sha256, sizeof(param->sha256), piid, "sha256");
    }
    return 0;
}

/* 按 OTA 状态填第 2 条属性，并给出对应的事件标识；状态不认识时返回 false。 */
static bool ota_report_fill_state(ota_report_t *report, int ota_state, int result, int percent)
{
    switch (ota_state)
    {
    case OTA_STATE_FAIL:
        /* 失败事件带失败结果码。 */
        report->eiid = AC_EIID_OTA_FAIL;
        report->args[1].info.piid = AC_PIID_OTA_CODE;
        report->vals[1].type = XIOT_PROPERTY_TYPE_UINT8;
        report->vals[1].u = (uint32_t)result;
        return true;
    case OTA_STATE_IN_PROGRESS:
        /* 进行中事件带下载百分比。 */
        report->eiid = AC_EIID_OTA_PROGRESS;
        report->args[1].info.piid = AC_PIID_PROGRESS;
        report->vals[1].type = XIOT_PROPERTY_TYPE_UINT8;
        report->vals[1].u = (uint32_t)percent;
        return true;
    case OTA_STATE_SUCCESS:
        /* 成功事件带目标固件版本。 */
        report->eiid = AC_EIID_OTA_SUCCESS;
        report->args[1].info.piid = AC_PIID_UPDATE_FIRM;
        report->vals[1].type = XIOT_PROPERTY_TYPE_STRING;
        report->vals[1].s = s_firm_ver;
        return true;
    default:
        /* 未知状态不生成云端事件。 */
        return false;
    }
}

/* 按 OTA 状态填好两条事件属性和事件标识；未知状态返回 false。 */
static bool ota_report_fill(ota_report_t *report, char *did, int ota_state, int result, int percent)
{
    memset(report, 0, sizeof(*report));

    /* 第 1 条属性固定是设备 DID。 */
    report->args[0].info.piid = AC_PIID_OTA_DID;
    report->args[0].vals = &report->vals[0];
    report->args[0].val_cnt = 1;
    report->vals[0].type = XIOT_PROPERTY_TYPE_STRING;
    report->vals[0].s = did;

    /* 第 2 条属性由 OTA 状态决定填什么。 */
    report->args[1].vals = &report->vals[1];
    report->args[1].val_cnt = 1;
    return ota_report_fill_state(report, ota_state, result, percent);
}

/* 组装 OTA 事件并发出去；发失败只记一条告警。 */
static void ota_report_send(void *client, const char *did, const ota_report_t *report, int ota_state)
{
    /* ids 是本条消息的包标识。 */
    char ids[OTA_PACKET_ID_MAX_LEN] = { 0 };

    xcp_client_get_packet_id(client, ids);

    /* evt 是组装好的 OTA 事件消息，发完就释放。 */
    cJSON *evt = xiot_event_occurred_message_create(ids, did, AC_SRV_OTA, (uint16_t)report->eiid,
                                                    report->args, OTA_REPORT_ARG_COUNT);

    if (!evt)
    {
        return;
    }
    if (xcp_client_send(client, evt) == -1)
    {
        joyinside_log_warn(TAG, "ota state report send failed (state=%d)", ota_state);
    }
    cJSON_Delete(evt);
}

/* ---------------------------- 对外 API ---------------------------- */

/**
 * @brief 保存 OTA 成功事件使用的固件版本。
 * @param[in] ver 固件版本字符串，NULL 表示清空。
 */
void iot_ota_set_firm_ver(const char *ver)
{
    /* 未提供版本时清空已保存内容。 */
    if (!ver)
    {
        s_firm_ver[0] = '\0';
        return;
    }

    /* 截断复制版本并保证字符串结尾。 */
    strncpy(s_firm_ver, ver, sizeof(s_firm_ver) - 1);
    s_firm_ver[sizeof(s_firm_ver) - 1] = '\0';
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

    /* client 是控制云客户端句柄；没连上就不报。 */
    void *client = iot_cloud_get_client();
    /* did 是上报事件里的设备标识。 */
    char did[OTA_DID_MAX_LEN] = { 0 };
    /* report 保存本次上报的属性和事件标识。 */
    ota_report_t report;

    /* 前置条件：客户端不在或云端未连接，事件发不出去。 */
    if (!client || !iot_cloud_is_connected())
    {
        return;
    }
    /* 前置条件：本机 DID 读不到或为空，构造不出事件。 */
    if (dev_info_get(KV_DEV_DID, did, sizeof(did)) != ESP_OK || did[0] == '\0')
    {
        joyinside_log_warn(TAG, "ota state report: no DID");
        return;
    }
    /* 前置条件：OTA 状态不认识，不生成云端事件。 */
    if (!ota_report_fill(&report, did, ota_state, result, percent))
    {
        return;
    }

    /* 第 1 步：组事件消息发出去。 */
    ota_report_send(client, did, &report, ota_state);
}

/**
 * @brief 遍历并校验 OTA 属性，填充升级参数。
 * @param[in] p OTA 组合属性集合。
 * @param[out] param 待填充的 OTA 参数。
 * @return 属性类型可接受时返回 0，否则返回 -1。
 */
int xiot_check_ota_message(xiot_props_t *p, xiot_ota_param_t *param)
{
    /* i 是当前遍历的属性下标。 */
    for (int i = 0; i < p->prop_cnt; i++)
    {
        /* 前置条件：这个属性的类型不被接受，整个参数作废。 */
        if (ota_parse_property(p->infos[i].piid, &p->vals[i], param) != 0)
        {
            return -1;
        }
    }
    return 0;
}
