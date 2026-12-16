/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

/*
 * JoyInside WS 侧：注册事件解析、ACTIVITY 上行组包、回执匹配。
 *
 * 报文字段名与枚举值集中在本文件顶部：技术方案 3.2/3.3 对 activityType、业务对象键名
 * 与改名枚举存在三处不一致（见施工文档 D2/D3/Q5），联调确认后只改这里的宏即可。
 */

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "joyinside.h"
#include "joyinside_log.h"
#include "joyinside_time.h"

#include "voiceprint.h"

extern int joyinside_ws_write_text(unsigned char *text, int len);

/* ---- 联调可切换的报文常量（Q5）----
 * 实测（2026-12-15 串口日志）：业务对象键必须发 "spk"，发 "voiceprint" 时云端回
 * {"code":400,"msg":"spk Data is null."}；activityType 用 CLIENT_UPDATE_SPK_CONTEXT 未被拒。 */
#define VP_JOY_TYPE_ACTIVITY        "ACTIVITY"
#define VP_JOY_ACT_UPDATE           "CLIENT_UPDATE_SPK_CONTEXT"
#define VP_JOY_ACT_QUERY            "CLIENT_QUERY_SPK_LIST"
#define VP_JOY_BODY_KEY             "spk"
#define VP_JOY_OP_DELETE            "DELETE"
#define VP_JOY_OP_RENAME            "UPDATE_USER_PROFILE"    /* D3 另写作 UPDATE_NICKNAME */
#define VP_JOY_OP_RENAME_ALT        "UPDATE_NICKNAME"
#define VP_JOY_OP_CLEAR             "CLEAR"

/* 注册事件里的字段（技术方案 2.3） */
#define VP_JOY_KEY_ARGS             "args"
#define VP_JOY_KEY_SPK_ID           "spkId"
#define VP_JOY_KEY_NICK             "nickname"

#define VP_ACTIVITY_ACK_TIMEOUT_MS  3000
#define VP_QUERY_ACK_TIMEOUT_MS     3000

typedef struct
{
    bool active;
    char mid[UUID_STRING_LEN + 1];
    int  op;                /* 在途请求的操作，用于回执按 activityData.operation 归属 */
    int  code;
} vp_inflight_t;

static SemaphoreHandle_t g_ack_sem = NULL;
static SemaphoreHandle_t g_req_lock = NULL;
static vp_inflight_t g_inflight;

static void vp_handle_spk_list_reply(cJSON *content);

int vp_joy_init(void)
{
    g_ack_sem = xSemaphoreCreateBinary();
    g_req_lock = xSemaphoreCreateMutex();
    if (g_ack_sem == NULL || g_req_lock == NULL)
    {
        joyinside_log_err("声纹[云端]: create joy objects failed");
        return -1;
    }
    memset(&g_inflight, 0, sizeof(g_inflight));
    return 0;
}

static cJSON *vp_build_activity(const char *mid, int op, const char *spk_id, const char *nick)
{
    cJSON *root;
    cJSON *content;
    cJSON *body;

    root = cJSON_CreateObject();
    if (root == NULL)
    {
        return NULL;
    }
    content = cJSON_CreateObject();
    body = cJSON_CreateObject();
    if (content == NULL || body == NULL)
    {
        cJSON_Delete(root);
        cJSON_Delete(content);
        cJSON_Delete(body);
        return NULL;
    }

    cJSON_AddStringToObject(root, "mid", mid);
    cJSON_AddStringToObject(root, "contentType", VP_JOY_TYPE_ACTIVITY);
    cJSON_AddItemToObject(root, "content", content);
    cJSON_AddStringToObject(content, "activityType", VP_JOY_ACT_UPDATE);
    cJSON_AddItemToObject(content, VP_JOY_BODY_KEY, body);

    switch (op)
    {
    case VP_OP_DELETE:
        cJSON_AddStringToObject(body, "operation", VP_JOY_OP_DELETE);
        cJSON_AddStringToObject(body, "spkId", (spk_id != NULL) ? spk_id : "");
        break;
    case VP_OP_RENAME:
        cJSON_AddStringToObject(body, "operation", VP_JOY_OP_RENAME);
        cJSON_AddStringToObject(body, "spkId", (spk_id != NULL) ? spk_id : "");
        cJSON_AddStringToObject(body, "nickname", (nick != NULL) ? nick : "");
        break;
    case VP_OP_CLEAR:
        cJSON_AddStringToObject(body, "operation", VP_JOY_OP_CLEAR);
        break;
    default:
        cJSON_Delete(root);
        return NULL;
    }
    return root;
}

/**
 * @brief 发一条 ACTIVITY 并等回执
 *
 * 同一时刻只允许一个在途请求：g_req_lock 串行化，回执按 activityType + operation 归属。
 * 返回云端 code，超时/未连接返回 VP_CODE_NO_LINK。
 */
static int vp_joy_exchange(cJSON *root, const char *mid, int op, uint32_t wait_ms)
{
    char *json;
    int code = VP_CODE_NO_LINK;

    json = cJSON_PrintUnformatted(root);
    if (json == NULL)
    {
        joyinside_log_err("声纹[云端]: activity json print failed");
        return -1;
    }

    vp_lock();
    g_inflight.active = true;
    g_inflight.op = op;
    g_inflight.code = VP_CODE_NO_LINK;
    snprintf(g_inflight.mid, sizeof(g_inflight.mid), "%s", mid);
    vp_unlock();

    if (g_ack_sem != NULL)
    {
        xSemaphoreTake(g_ack_sem, 0);   /* 丢掉上一次残留 */
    }

    if (joyinside_ws_write_text((unsigned char *)json, (int)strlen(json)) != 0)
    {
        joyinside_log_err("声纹[云端]: ws write activity failed");
        vp_lock();
        g_inflight.active = false;
        vp_unlock();
        cJSON_free(json);
        return -1;
    }
    joyinside_log_debug("声纹[云端]: ↑ JSON：%s", json);
    joyinside_log_info("声纹[云端]: ↑ 已发出 ACTIVITY mid=%s，等回执 %u ms", mid, (unsigned)wait_ms);
    cJSON_free(json);

    if (g_ack_sem != NULL && xSemaphoreTake(g_ack_sem, pdMS_TO_TICKS(wait_ms)) == pdTRUE)
    {
        vp_lock();
        code = g_inflight.code;
        vp_unlock();
    }
    else
    {
        joyinside_log_warn("声纹[云端]: ← 回执超时（%u ms 内没收到 EVENT/activityType），按未连接处理",
                           (unsigned)wait_ms);
        code = VP_CODE_NO_LINK;
    }

    vp_lock();
    g_inflight.active = false;
    vp_unlock();

    /* 发完续期空闲断连定时器，连接仍按 30 分钟空闲释放 */
    joyinside_cloud_timer_reset();
    return code;
}

int vp_send_activity(int op, const char *spk_id, const char *nick)
{
    char mid[UUID_STRING_LEN + 1] = {0};
    cJSON *root;
    int code;

    if (!joyinside_cloud_is_connected())
    {
        return VP_CODE_NO_LINK;
    }
    if (op != VP_OP_DELETE && op != VP_OP_RENAME && op != VP_OP_CLEAR)
    {
        return -1;
    }
    if (uuid_generate(mid) != 0)
    {
        joyinside_log_err("声纹[云端]: uuid generate failed");
        return -1;
    }

    root = vp_build_activity(mid, op, spk_id, nick);
    if (root == NULL)
    {
        return -1;
    }

    joyinside_log_info("声纹[云端]: ↑ ACTIVITY %s spkId=\"%s\" 昵称=\"%s\"（%dB）",
                       vp_op_name(op), (spk_id != NULL) ? spk_id : "-",
                       (nick != NULL) ? nick : "-", (nick != NULL) ? (int)strlen(nick) : 0);

    if (g_req_lock != NULL)
    {
        xSemaphoreTake(g_req_lock, portMAX_DELAY);
    }
    code = vp_joy_exchange(root, mid, op, VP_ACTIVITY_ACK_TIMEOUT_MS);
    if (g_req_lock != NULL)
    {
        xSemaphoreGive(g_req_lock);
    }

    cJSON_Delete(root);
    joyinside_log_info("声纹[云端]: ← 上行结果 code=%d（%s）", code, vp_code_name(code));
    return code;
}

/* 表损坏时向云端拉一次列表，回执由 vp_on_activity_reply 处理 */
void vp_request_spk_list(void)
{
    char mid[UUID_STRING_LEN + 1] = {0};
    cJSON *root;
    cJSON *content;
    int code;

    if (!joyinside_cloud_is_connected())
    {
        return;
    }
    if (uuid_generate(mid) != 0)
    {
        return;
    }

    root = cJSON_CreateObject();
    content = cJSON_CreateObject();
    if (root == NULL || content == NULL)
    {
        cJSON_Delete(root);
        cJSON_Delete(content);
        return;
    }
    cJSON_AddStringToObject(root, "mid", mid);
    cJSON_AddStringToObject(root, "contentType", VP_JOY_TYPE_ACTIVITY);
    cJSON_AddItemToObject(root, "content", content);
    cJSON_AddStringToObject(content, "activityType", VP_JOY_ACT_QUERY);

    if (g_req_lock != NULL)
    {
        xSemaphoreTake(g_req_lock, portMAX_DELAY);
    }
    code = vp_joy_exchange(root, mid, VP_OP_NONE, VP_QUERY_ACK_TIMEOUT_MS);
    if (g_req_lock != NULL)
    {
        xSemaphoreGive(g_req_lock);
    }
    cJSON_Delete(root);

    joyinside_log_info("声纹[云端]: ← 查询声纹列表结果 code=%d（%s）", code, vp_code_name(code));
}

void vp_on_skill_event(cJSON *data_obj)
{
    cJSON *args;
    cJSON *spk;
    cJSON *nick;
    vp_msg_t msg;

    if (data_obj == NULL)
    {
        return;
    }

    args = cJSON_GetObjectItem(data_obj, VP_JOY_KEY_ARGS);
    if (!cJSON_IsObject(args))
    {
        joyinside_log_warn("声纹[云端]: register event without args, drop");
        return;
    }
    spk = cJSON_GetObjectItem(args, VP_JOY_KEY_SPK_ID);
    nick = cJSON_GetObjectItem(args, VP_JOY_KEY_NICK);

    if (!cJSON_IsString(spk) || spk->valuestring == NULL || spk->valuestring[0] == '\0')
    {
        /* 没有主键无法入库，注册事件也没有回执通道 */
        joyinside_log_warn("声纹[云端]: register event without spkId, drop");
        return;
    }
    if (strlen(spk->valuestring) >= VP_SPK_ID_MAX)
    {
        joyinside_log_warn("声纹[云端]: spkId too long, drop");
        return;
    }

    memset(&msg, 0, sizeof(msg));
    msg.type = VP_MSG_JOY_UPSERT;
    snprintf(msg.spk_id, sizeof(msg.spk_id), "%s", spk->valuestring);
    if (cJSON_IsString(nick) && nick->valuestring != NULL)
    {
        snprintf(msg.nick, sizeof(msg.nick), "%s", nick->valuestring);
    }
    vp_msg_post(&msg);

    joyinside_log_info("声纹[云端]: ↓ 注册事件 spkId=\"%s\" 昵称=\"%s\"（%dB）",
                       msg.spk_id, msg.nick, (int)strlen(msg.nick));
}

/* 云端列表回执：{activityData:{spkNum, spkList:[{spkId, nickname}]}} */
static void vp_handle_spk_list_reply(cJSON *content)
{
    cJSON *data;
    cJSON *list;
    cJSON *item;
    vp_msg_t msg;
    int slot = 0;

    data = cJSON_GetObjectItem(content, "activityData");
    if (!cJSON_IsObject(data))
    {
        joyinside_log_warn("声纹[云端]: spk list reply without activityData");
        return;
    }
    list = cJSON_GetObjectItem(data, "spkList");
    if (!cJSON_IsArray(list))
    {
        joyinside_log_warn("声纹[云端]: spk list reply without spkList");
        return;
    }

    vp_lock();
    vp_table_clear();
    cJSON_ArrayForEach(item, list)
    {
        cJSON *spk;
        cJSON *nick;

        if (slot >= VP_SLOT_MAX)
        {
            break;
        }
        spk = cJSON_GetObjectItem(item, "spkId");
        nick = cJSON_GetObjectItem(item, "nickname");
        if (!cJSON_IsString(spk) || spk->valuestring == NULL || spk->valuestring[0] == '\0')
        {
            continue;
        }
        if (strlen(spk->valuestring) >= VP_SPK_ID_MAX)
        {
            continue;
        }
        vp_slot_fill(slot, spk->valuestring,
                     (cJSON_IsString(nick) && nick->valuestring != NULL) ? nick->valuestring : "");
        slot++;
    }
    vp_store_save();
    vp_unlock();

    joyinside_log_info("声纹[云端]: ↓ 云端列表回执，重建了 %d 个槽位", slot);

    memset(&msg, 0, sizeof(msg));
    msg.type = VP_MSG_TABLE_REBUILT;
    vp_msg_post(&msg);
}

/**
 * @brief 处理声纹 ACTIVITY 回执
 *
 * 由 cloud_recv_process() 在判定 code!=200 之前调用，命中返回 1 让调用方丢弃该消息。
 * 归属依赖 activityType + activityData.operation（roundId 前缀只作兼容快速路径），
 * 顶层 code 决定成败。
 */
static bool vp_joy_op_matches(int op, cJSON *activity_data)
{
    cJSON *operation;
    const char *text;

    if (!cJSON_IsObject(activity_data))
    {
        return false;
    }
    operation = cJSON_GetObjectItem(activity_data, "operation");
    if (!cJSON_IsString(operation) || operation->valuestring == NULL)
    {
        return false;
    }
    text = operation->valuestring;

    switch (op)
    {
    case VP_OP_DELETE:
        return (strcmp(text, VP_JOY_OP_DELETE) == 0);
    case VP_OP_CLEAR:
        return (strcmp(text, VP_JOY_OP_CLEAR) == 0);
    case VP_OP_RENAME:
        return (strcmp(text, VP_JOY_OP_RENAME) == 0 || strcmp(text, VP_JOY_OP_RENAME_ALT) == 0);
    default:
        return false;
    }
}

int vp_on_activity_reply(cJSON *root_obj)
{
    cJSON *content;
    cJSON *type;
    cJSON *round_id;
    cJSON *code_obj;
    cJSON *data;
    int code = VP_CODE_NO_LINK;
    bool hit = false;

    if (root_obj == NULL)
    {
        return 0;
    }

    content = cJSON_GetObjectItem(root_obj, "content");
    if (!cJSON_IsObject(content))
    {
        return 0;
    }
    type = cJSON_GetObjectItem(content, "activityType");
    if (!cJSON_IsString(type) || type->valuestring == NULL)
    {
        return 0;
    }

    if (strcmp(type->valuestring, VP_JOY_ACT_QUERY) == 0)
    {
        vp_handle_spk_list_reply(content);
        return 1;
    }

    round_id = cJSON_GetObjectItem(content, "roundId");
    if (!cJSON_IsString(round_id) || round_id->valuestring == NULL)
    {
        return 0;
    }

    code_obj = cJSON_GetObjectItem(root_obj, "code");
    if (cJSON_IsNumber(code_obj))
    {
        code = code_obj->valueint;
    }

    data = cJSON_GetObjectItem(content, "activityData");

    /*
     * 实测（2026-12-15 20:11:40）：云端回执的 roundId 是「会话 requestId + _序号」，
     * 不回带我们上行的 mid，所以不能只靠 mid 前缀匹配。归属规则：
     *   1) roundId 以在途 mid 开头（云端将来若回带则直接命中）；
     *   2) 否则按 activityType + 回带的 activityData.operation 与在途操作比对（单在途串行化）。
     */
    vp_lock();
    if (g_inflight.active)
    {
        if (strncmp(round_id->valuestring, g_inflight.mid, strlen(g_inflight.mid)) == 0)
        {
            hit = true;
        }
        else if (strcmp(type->valuestring, VP_JOY_ACT_UPDATE) == 0 &&
                 vp_joy_op_matches(g_inflight.op, data))
        {
            hit = true;
        }
        if (hit)
        {
            g_inflight.code = code;
        }
    }
    vp_unlock();

    if (!hit)
    {
        joyinside_log_debug("声纹[云端]: 回执 roundId=%s 与在途请求不匹配，忽略",
                            round_id->valuestring);
        return 0;
    }

    if (cJSON_IsObject(data))
    {
        cJSON *operation = cJSON_GetObjectItem(data, "operation");
        if (cJSON_IsString(operation) && operation->valuestring != NULL)
        {
            joyinside_log_info("声纹[云端]:     回执回带 operation=%s", operation->valuestring);
        }
    }

    joyinside_log_info("声纹[云端]: ← 回执 code=%d（%s）roundId=%s",
                       code, vp_code_name(code), round_id->valuestring);
    if (g_ack_sem != NULL)
    {
        xSemaphoreGive(g_ack_sem);
    }
    return 1;
}
