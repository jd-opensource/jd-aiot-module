/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

/*
 * 三方同步中枢：发件箱 + 单 worker + 回执销账。
 *
 * 硬性约束：
 *   1. 所有串口/云端应答都由 worker 发，串口与 WS 回调只入队；
 *   2. worker 会写 NVS，栈必须分配在内部 RAM（MALLOC_CAP_INTERNAL）；
 *   3. 同一 spkId 的操作按"本地生效先后"只留最新一条（LWW）。
 */

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/idf_additions.h"
#include "esp_heap_caps.h"

#include "joyinside.h"
#include "joyinside_kv.h"
#include "joyinside_log.h"
#include "joyinside_global.h"
#include "joyinside_err.h"
#include "cloud.h"
#include "wifi_manager.h"
#include "object_model.h"

#include "voiceprint.h"

#define VP_WORKER_STACK             (8 * 1024)  /* 单位字节；必须内部 RAM，worker 会写 Flash */
#define VP_WORKER_PRIO              5
#define VP_WORKER_TICK_MS           500
#define VP_MSG_QUEUE_LEN            8

#define VP_WS_CONNECT_WAIT_MS       2000
#define VP_MCU_DELETE_BATCH_MS      6000

#define VP_FLUSH_BACKOFF_MIN_MS     2000
#define VP_FLUSH_BACKOFF_MAX_MS     32000
#define VP_FLUSH_RETRY_MAX          5           /* 5 次退避后转为 60 s 周期 */
#define VP_FLUSH_RETRY_SLOW_MS      60000

#define VP_DELIVER_DONE             0
#define VP_DELIVER_RETRY            1
#define VP_DELIVER_DROP             2
#define VP_DELIVER_DEFER            3           /* 网络/平台未就绪，挂起等联网，不算失败重试 */

static QueueHandle_t g_msg_queue = NULL;
static SemaphoreHandle_t g_ws_conn_sem = NULL;
static volatile bool g_resetting = false;
static bool g_need_rebuild = false;

/* 发件箱项的下次尝试时刻与已销账的最新 seq，都是纯 RAM 状态，重启后从 outbox 重建 */
static int64_t g_next_try_ms[VP_OUTBOX_MAX];
static uint32_t g_flushed_seq[VP_SLOT_MAX];

int64_t vp_now_ms(void)
{
    return (int64_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

const char *vp_op_name(int op)
{
    switch (op)
    {
    case VP_OP_UPSERT:
        return "UPSERT(云端注册)";
    case VP_OP_RENAME:
        return "RENAME(改昵称)";
    case VP_OP_DELETE:
        return "DELETE(删除)";
    case VP_OP_CLEAR:
        return "CLEAR(清空)";
    default:
        return "NONE";
    }
}

const char *vp_code_name(int code)
{
    switch (code)
    {
    case VP_CODE_OK:
        return "成功";
    case VP_CODE_NO_LINK:
        return "未连接/回执超时";
    case VP_CODE_SPK_NOT_FOUND:
        return "声纹不存在";
    case VP_CODE_NICK_DUP:
        return "昵称重复";
    case VP_CODE_NICK_INVALID:
        return "昵称格式非法";
    case VP_CODE_SERVER_ERR:
        return "服务内部错误";
    default:
        return "其它错误";
    }
}

/* 日志用：发件箱 targets 位翻译成可读文本 */
static const char *vp_target_text(uint8_t targets)
{
    if (targets == (VP_TARGET_JOY | VP_TARGET_MCU))
    {
        return "JOY+MCU";
    }
    if (targets == (VP_TARGET_MCU | VP_TARGET_XIOT))
    {
        return "MCU+XIOT";
    }
    if (targets == VP_TARGET_JOY)
    {
        return "JOY";
    }
    if (targets == VP_TARGET_MCU)
    {
        return "MCU";
    }
    if (targets == VP_TARGET_XIOT)
    {
        return "XIOT";
    }
    return "多目标";
}

void vp_set_resetting(bool on)
{
    g_resetting = on;
}

bool vp_resetting(void)
{
    return g_resetting;
}

void vp_ws_conn_signal(void)
{
    if (g_ws_conn_sem)
    {
        xSemaphoreGive(g_ws_conn_sem);
    }
}

bool vp_clear_flag_exists(void)
{
    uint8_t flag = 0;
    int len = (int)sizeof(flag);

    if (joyinside_kv_get(VP_KV_CLEAR_FLAG, &flag, &len) != 0)
    {
        return false;
    }
    return (len == (int)sizeof(flag));
}

void vp_clear_flag_clear(void)
{
    (void)joyinside_kv_del(VP_KV_CLEAR_FLAG);
}

/*
 * 判定当前是否具备连向 JoyInside 的网络条件：
 *   - WS 已连接直接放行；
 *   - 否则必须 Wi-Fi 真实在线且 XIOT 已连上平台（避免断网或仅连局域网时反复无效建连）。
 */
static bool vp_can_reach_joy(void)
{
    if (joyinside_cloud_is_connected() != 0)
    {
        return true;
    }
    if (wifi_manager_is_connected() == 0)
    {
        return false;
    }
    return (joyinside_iot_cloud_is_connected() != 0);
}

/**
 * @brief 确保 WS 在线
 *
 * WS 空闲 30 分钟会主动断开且不自动重连，因此上行前必须按需建连：
 * 仅在网络与平台就绪时调 joyinside_cloud_connect() 并等连接信号，离线直接走离线路径。
 */
bool vp_ensure_ws_connected(uint32_t wait_ms)
{
    int ret;

    if (joyinside_cloud_is_connected() != 0)
    {
        return true;
    }
    if (!vp_can_reach_joy())
    {
        joyinside_log_info("声纹[同步]: 网络或平台未就绪，跳过 WS 建连");
        return false;
    }

    if (g_ws_conn_sem)
    {
        xSemaphoreTake(g_ws_conn_sem, 0);   /* 丢掉上一次残留的信号 */
    }

    ret = joyinside_cloud_connect();
    if (ret != JOYINSIDE_ERR_OK && ret != JOYINSIDE_ERR_BUSY)
    {
        joyinside_log_warn("声纹[同步]: cloud connect ret %d", ret);
        return false;
    }
    if (g_ws_conn_sem && wait_ms > 0)
    {
        (void)xSemaphoreTake(g_ws_conn_sem, pdMS_TO_TICKS(wait_ms));
    }
    return (joyinside_cloud_is_connected() != 0);
}

void vp_msg_post(const vp_msg_t *msg)
{
    if (g_msg_queue == NULL || msg == NULL)
    {
        return;
    }
    if (xQueueSend(g_msg_queue, msg, 0) != pdTRUE)
    {
        joyinside_log_warn("声纹[同步]: msg queue full, drop type %d", msg->type);
    }
}

void vp_wake_worker(void)
{
    vp_msg_t msg;

    if (g_msg_queue == NULL)
    {
        return;
    }
    memset(&msg, 0, sizeof(msg));
    msg.type = VP_MSG_NONE;
    (void)xQueueSend(g_msg_queue, &msg, 0);
}

/* 入队：同 spkId 只保留最新一条；CLEAR 覆盖所有待投递项 */
int vp_enqueue(int op, int slot, uint8_t targets, const char *spk_id,
               const char *nick, const char *old_nick, uint32_t base_rev)
{
    vp_store_t *store;
    char slot_text[16] = "全表";
    int idx = -1;
    int i;

    if (g_resetting)
    {
        return -1;
    }
    if (targets == 0)
    {
        return 0;
    }
    if (slot >= 1 && slot <= VP_SLOT_MAX)
    {
        snprintf(slot_text, sizeof(slot_text), "槽%d", slot);
    }

    vp_lock();
    store = vp_store();

    if (op == VP_OP_CLEAR)
    {
        memset(store->out.items, 0, sizeof(store->out.items));
        store->out.cnt = 0;
    }
    else
    {
        for (i = 0; i < VP_OUTBOX_MAX; i++)
        {
            if (store->out.items[i].op == VP_OP_NONE)
            {
                continue;
            }
            if (store->out.items[i].op == VP_OP_CLEAR)
            {
                /* CLEAR 是超集，旧操作不用再投递 */
                vp_unlock();
                return 0;
            }
            if (spk_id != NULL && strcmp(store->out.items[i].spk_id, spk_id) == 0)
            {
                idx = i;
                break;
            }
        }
    }

    if (idx < 0)
    {
        for (i = 0; i < VP_OUTBOX_MAX; i++)
        {
            if (store->out.items[i].op == VP_OP_NONE)
            {
                idx = i;
                break;
            }
        }
        if (idx < 0)
        {
            joyinside_log_warn("声纹[同步]: 发件箱已满（%d 条），丢弃操作 %s", VP_OUTBOX_MAX, vp_op_name(op));
            vp_unlock();
            return -1;
        }
        if (store->out.cnt < VP_OUTBOX_MAX)
        {
            store->out.cnt++;
        }
    }

    vp_pending_t *item = &store->out.items[idx];
    memset(item, 0, sizeof(*item));
    item->op = (uint8_t)op;
    item->slot = (uint8_t)slot;
    item->targets = targets;
    item->retry = 0;
    item->seq = vp_alloc_seq();
    item->base_rev = base_rev;
    snprintf(item->spk_id, sizeof(item->spk_id), "%s", (spk_id != NULL) ? spk_id : "");
    snprintf(item->nick, sizeof(item->nick), "%s", (nick != NULL) ? nick : "");
    snprintf(item->old_nick, sizeof(item->old_nick), "%s", (old_nick != NULL) ? old_nick : "");
    g_next_try_ms[idx] = 0;
    vp_store_save();

    joyinside_log_info("声纹[同步]: 入队 %s %s seq=%u 目标=%s 待投递昵称=\"%s\"（%dB）",
                       vp_op_name(op), slot_text, item->seq, vp_target_text(targets),
                       item->nick, (int)strlen(item->nick));
    vp_unlock();

    vp_wake_worker();
    return 0;
}

/* 上报某槽的标识/昵称变化：在线立即 change，离线置脏等重连全量 */
static void vp_report_slot(int slot, bool with_nick)
{
    int piids[2];
    int count = 0;

    if (slot < 0 || slot >= VP_SLOT_MAX)
    {
        return;
    }
    piids[count++] = VP_PROP_ID_1 + slot * 2;
    if (with_nick)
    {
        piids[count++] = VP_PROP_NICK_1 + slot * 2;
    }
    vp_xiot_change(count, piids);
}

static int vp_collect_occupied(uint8_t *out, int max)
{
    int i;
    int count = 0;

    for (i = 0; i < VP_SLOT_MAX && count < max; i++)
    {
        if (vp_store()->db.slots[i].used != 0)
        {
            out[count++] = (uint8_t)(i + 1);
        }
    }
    return count;
}

static bool vp_table_is_empty(void)
{
    bool empty = true;
    int i;

    vp_lock();
    for (i = 0; i < VP_SLOT_MAX; i++)
    {
        if (vp_store()->db.slots[i].used != 0)
        {
            empty = false;
            break;
        }
    }
    vp_unlock();
    return empty;
}

/* 云端注册事件：按 spkId upsert，命中只覆盖昵称 */
static void vp_handle_joy_upsert(const char *spk_id, const char *nick)
{
    int slot;
    bool changed = false;

    if (spk_id == NULL || spk_id[0] == '\0')
    {
        return;
    }

    vp_lock();
    slot = vp_slot_find_by_spk(spk_id);
    if (slot >= 0)
    {
        if (strcmp(vp_store()->db.slots[slot].nick, (nick != NULL) ? nick : "") == 0)
        {
            vp_unlock();     /* 注册事件会下发两次，第二次常是同值 */
            return;
        }
        vp_slot_set_nick(slot, nick);
        changed = true;
    }
    else
    {
        slot = vp_slot_alloc();
        if (slot < 0)
        {
            vp_unlock();
            joyinside_log_warn("声纹[同步]: 5 槽已满，丢弃云端注册 spkId=\"%s\"", spk_id);
            return;
        }
        vp_slot_fill(slot, spk_id, nick);
        joyinside_log_info("声纹[同步]: 注册 spkId=\"%s\" → 槽%d 昵称=\"%s\"（%dB）",
                           spk_id, slot + 1, (nick != NULL) ? nick : "",
                           (nick != NULL) ? (int)strlen(nick) : 0);
        changed = true;
    }
    if (changed)
    {
        vp_store_save();
    }
    vp_unlock();

    if (!changed)
    {
        return;
    }
    vp_report_slot(slot, true);
    vp_enqueue(VP_OP_UPSERT, slot + 1, VP_TARGET_MCU, spk_id, nick, "", 0);
}

/* 0x0421 length=0：删除全部，1 次 ACTIVITY CLEAR 代替 5 次 DELETE */
static void vp_handle_mcu_clear(void)
{
    uint8_t occupied[VP_SLOT_MAX];
    uint8_t deleted[VP_SLOT_MAX];
    int occupied_cnt;
    int deleted_cnt = 0;
    int i;

    vp_lock();
    occupied_cnt = vp_collect_occupied(occupied, VP_SLOT_MAX);
    vp_unlock();

    if (vp_ensure_ws_connected(VP_WS_CONNECT_WAIT_MS))
    {
        int code = vp_send_activity(VP_OP_CLEAR, NULL, NULL);
        if (code == VP_CODE_OK)
        {
            vp_lock();
            vp_table_clear();
            vp_store_save();
            vp_unlock();
            deleted_cnt = occupied_cnt;
            memcpy(deleted, occupied, sizeof(deleted));
        }
        else
        {
            /* 已告知 MCU 失败，就绝不后台偷删 */
            joyinside_log_warn("声纹[同步]: 云端拒绝清空 code=%d（%s），本地表保持不变",
                               code, vp_code_name(code));
        }
    }
    else
    {
        vp_lock();
        vp_table_clear();
        vp_store_save();
        vp_unlock();
        vp_enqueue(VP_OP_CLEAR, 0, VP_TARGET_JOY, "", "", "", 0);
        deleted_cnt = occupied_cnt;
        memcpy(deleted, occupied, sizeof(deleted));
    }

    vp_mcu_reply_delete(deleted, deleted_cnt);
    for (i = 0; i < deleted_cnt; i++)
    {
        vp_report_slot(deleted[i] - 1, true);
    }
}

/* 0x0421 length>0：删除指定序号 */
static void vp_handle_mcu_delete_slots(const uint8_t *data, uint16_t len)
{
    uint8_t wanted[VP_SLOT_MAX];
    uint8_t deleted[VP_SLOT_MAX];
    int wanted_cnt = 0;
    int deleted_cnt = 0;
    uint8_t count;
    int i;

    count = data[0];
    if ((uint16_t)count > (uint16_t)(len - 1))
    {
        count = (uint8_t)(len - 1);
    }
    if (count > VP_SLOT_MAX)
    {
        count = VP_SLOT_MAX;
    }

    vp_lock();
    for (i = 0; i < (int)count; i++)
    {
        uint8_t no = data[1 + i];
        int k;
        bool dup = false;

        if (no < 1 || no > VP_SLOT_MAX)
        {
            continue;
        }
        for (k = 0; k < wanted_cnt; k++)
        {
            if (wanted[k] == no)
            {
                dup = true;
                break;
            }
        }
        if (dup || !vp_slot_is_used(no - 1))
        {
            continue;
        }
        wanted[wanted_cnt++] = no;
    }
    vp_unlock();

    if (wanted_cnt == 0)
    {
        vp_mcu_reply_delete(NULL, 0);
        return;
    }

    if (vp_ensure_ws_connected(VP_WS_CONNECT_WAIT_MS))
    {
        int64_t deadline = vp_now_ms() + VP_MCU_DELETE_BATCH_MS;

        for (i = 0; i < wanted_cnt; i++)
        {
            int slot = wanted[i] - 1;
            char spk_id[VP_SPK_ID_MAX] = {0};
            int code;

            if (vp_now_ms() > deadline)
            {
                joyinside_log_warn("声纹[同步]: 删除批次总超时，剩余 %d 个序号按未删除回报",
                                   wanted_cnt - i);
                break;
            }

            vp_lock();
            if (vp_slot_is_used(slot))
            {
                snprintf(spk_id, sizeof(spk_id), "%s", vp_store()->db.slots[slot].spk_id);
            }
            vp_unlock();
            if (spk_id[0] == '\0')
            {
                continue;
            }

            code = vp_send_activity(VP_OP_DELETE, spk_id, NULL);
            if (code == VP_CODE_OK || code == VP_CODE_SPK_NOT_FOUND)
            {
                vp_lock();
                vp_slot_delete(slot);
                vp_store_save();
                vp_unlock();
                deleted[deleted_cnt++] = (uint8_t)(slot + 1);
            }
            else
            {
                joyinside_log_warn("声纹[同步]: 槽%d 删除被云端拒绝 code=%d（%s），本地不变且不入发件箱",
                                   slot + 1, code, vp_code_name(code));
            }
        }
    }
    else
    {
        for (i = 0; i < wanted_cnt; i++)
        {
            int slot = wanted[i] - 1;
            char spk_id[VP_SPK_ID_MAX] = {0};

            vp_lock();
            if (vp_slot_is_used(slot))
            {
                snprintf(spk_id, sizeof(spk_id), "%s", vp_store()->db.slots[slot].spk_id);
                vp_slot_delete(slot);
                vp_store_save();
            }
            vp_unlock();
            if (spk_id[0] == '\0')
            {
                continue;
            }
            vp_enqueue(VP_OP_DELETE, slot + 1, VP_TARGET_JOY, spk_id, "", "", 0);
            deleted[deleted_cnt++] = (uint8_t)(slot + 1);
        }
    }

    vp_mcu_reply_delete(deleted, deleted_cnt);
    for (i = 0; i < deleted_cnt; i++)
    {
        vp_report_slot(deleted[i] - 1, true);
    }
}

static void vp_handle_mcu_delete(const uint8_t *data, uint16_t len)
{
    if (len == 0)
    {
        vp_handle_mcu_clear();
        return;
    }
    vp_handle_mcu_delete_slots(data, len);
}

/* 0x0422：MCU 改昵称 */
static void vp_handle_mcu_rename(const uint8_t *data, uint16_t len)
{
    uint8_t slot_no;
    uint8_t nick_len;
    char nick[VP_NICK_MAX] = {0};
    char nick_trim[VP_NICK_MAX] = {0};
    char old_nick[VP_NICK_MAX] = {0};
    char spk_id[VP_SPK_ID_MAX] = {0};
    uint32_t base_rev = 0;
    int slot;
    uint8_t reply = 1;

    if (len < 2)
    {
        vp_mcu_reply_rename(1);
        return;
    }

    slot_no = data[0];
    nick_len = data[1];
    if (slot_no < 1 || slot_no > VP_SLOT_MAX || nick_len == 0 || nick_len >= VP_NICK_MAX ||
        (uint16_t)(nick_len + 2) > len)
    {
        vp_mcu_reply_rename(1);
        return;
    }
    memcpy(nick, &data[2], nick_len);
    nick[nick_len] = '\0';
    if (strlen(nick) != nick_len)
    {
        vp_mcu_reply_rename(1);     /* 昵称中间带 '\0' */
        return;
    }

    slot = slot_no - 1;
    vp_lock();
    if (!vp_slot_is_used(slot) || !vp_nick_ok(slot, nick))
    {
        vp_unlock();
        vp_mcu_reply_rename(1);
        return;
    }
    vp_nick_trim(nick, nick_trim, sizeof(nick_trim));
    snprintf(old_nick, sizeof(old_nick), "%s", vp_store()->db.slots[slot].nick);
    snprintf(spk_id, sizeof(spk_id), "%s", vp_store()->db.slots[slot].spk_id);
    base_rev = vp_store()->db.slots[slot].rev;
    vp_unlock();

    if (vp_ensure_ws_connected(VP_WS_CONNECT_WAIT_MS))
    {
        int code = vp_send_activity(VP_OP_RENAME, spk_id, nick_trim);

        if (code == VP_CODE_OK)
        {
            vp_lock();
            /* WS 往返期间可能被别的操作改过，rev 变了就不再覆盖（LWW） */
            if (vp_slot_is_used(slot) &&
                strcmp(vp_store()->db.slots[slot].spk_id, spk_id) == 0 &&
                vp_store()->db.slots[slot].rev == base_rev)
            {
                vp_slot_set_nick(slot, nick_trim);
                vp_store_save();
            }
            vp_unlock();
            vp_report_slot(slot, true);
            reply = 0;
        }
        else if (code == VP_CODE_SPK_NOT_FOUND)
        {
            /* 云端已无此声纹，等价删除，并通知 MCU 清掉本地记录 */
            vp_lock();
            vp_slot_delete(slot);
            vp_store_save();
            vp_unlock();
            vp_report_slot(slot, true);
            vp_mcu_notify_delete(&slot_no, 1);
        joyinside_log_warn("声纹[同步]: 槽%d 改名遇 40401（云端已无声纹），降级为删除并通知 MCU",
                           slot_no);
            reply = 1;
        }
        else
        {
            joyinside_log_warn("声纹[同步]: 槽%d 改名被云端拒绝 code=%d（%s），本地不变",
                               slot_no, code, vp_code_name(code));
            reply = 1;
        }
    }
    else
    {
        vp_lock();
        vp_slot_set_nick(slot, nick_trim);
        base_rev = vp_store()->db.slots[slot].rev;
        vp_store_save();
        vp_unlock();
        vp_enqueue(VP_OP_RENAME, slot + 1, VP_TARGET_JOY, spk_id, nick_trim, old_nick, base_rev);
        vp_report_slot(slot, true);
        reply = 0;
    }

    vp_mcu_reply_rename(reply);
}

/* 云端回 40401 的改名：删除本地 + 补通知另两方 */
static void vp_apply_rename_spk_missing(const vp_pending_t *item)
{
    int slot;
    uint8_t slot_no = 0;

    vp_lock();
    slot = vp_slot_find_by_spk(item->spk_id);
    if (slot >= 0)
    {
        vp_slot_delete(slot);
        vp_store_save();
        slot_no = (uint8_t)(slot + 1);
    }
    vp_unlock();

    joyinside_log_warn("声纹[同步]: 云端已无 spkId=\"%s\"，改名作废并按删除收敛", item->spk_id);
    if (slot_no != 0)
    {
        vp_report_slot(slot_no - 1, true);
        vp_mcu_notify_delete(&slot_no, 1);
    }
}

/* 云端回 40901/42201：未被更新的 LWW 覆盖时回滚昵称，并把回滚值补发另两方 */
static void vp_apply_nick_rejected(const vp_pending_t *item)
{
    int slot;
    bool rolled = false;
    char old_nick[VP_NICK_MAX] = {0};

    vp_lock();
    slot = vp_slot_find_by_spk(item->spk_id);
    if (slot >= 0 && vp_store()->db.slots[slot].rev == item->base_rev)
    {
        snprintf(old_nick, sizeof(old_nick), "%s", item->old_nick);
        vp_slot_set_nick(slot, old_nick);
        vp_store_save();
        rolled = true;
    }
    vp_unlock();

    if (!rolled)
    {
        joyinside_log_warn("声纹[同步]: spkId=\"%s\" 已被更新的操作覆盖，跳过回滚", item->spk_id);
        return;
    }

    joyinside_log_warn("声纹[同步]: 云端拒绝昵称，槽%d 昵称回滚为 \"%s\"（%dB），补发 XIOT 与 MCU",
                       slot + 1, old_nick, (int)strlen(old_nick));
    vp_report_slot(slot, true);
    vp_mcu_notify_update(slot + 1, old_nick);
}

/* 投递一条发件箱项；item->targets 会被就地扣掉已完成的位 */
static int vp_delivery_run(vp_pending_t *item)
{
    char slot_text[16] = "全表";

    if (item->slot >= 1 && item->slot <= VP_SLOT_MAX)
    {
        snprintf(slot_text, sizeof(slot_text), "槽%d", item->slot);
    }
    joyinside_log_info("声纹[同步]: 投递 %s %s 目标=%s 第%d次 昵称=\"%s\"",
                       vp_op_name(item->op), slot_text, vp_target_text(item->targets),
                       item->retry + 1, item->nick);

    /* UPSERT 是云端下发的注册事件，云端本来就持有该声纹，只通知 XIOT/MCU */
    if (item->op == VP_OP_UPSERT)
    {
        item->targets &= (uint8_t)(~VP_TARGET_JOY);
    }

    /*
     * MCU 通知先发：本地已经生效，通知只发一次、不等回执，与云端成败无关。
     * 放在云端之前还能避免"云端重试导致 MCU 被反复通知"。
     */
    if ((item->targets & VP_TARGET_MCU) != 0)
    {
        bool sent;

        if (item->op == VP_OP_CLEAR)
        {
            sent = vp_mcu_notify_delete(NULL, 0);
        }
        else if (item->op == VP_OP_DELETE)
        {
            uint8_t slot_no = item->slot;
            sent = vp_mcu_notify_delete(&slot_no, 1);
        }
        else
        {
            sent = vp_mcu_notify_update(item->slot, item->nick);
        }
        if (!sent)
        {
            /* 串口队列满也按"已通知"收口，MCU 需要时可自己发 0x0420 拉全表兜底 */
            joyinside_log_warn("声纹[同步]: %s 的 MCU 通知没发出去，按通知一次收口、不再重试",
                               vp_op_name(item->op));
        }
        item->targets &= (uint8_t)(~VP_TARGET_MCU);
    }

    if ((item->targets & VP_TARGET_JOY) != 0)
    {
        int code;

        if (!vp_can_reach_joy())
        {
            return VP_DELIVER_DEFER;
        }
        if (!vp_ensure_ws_connected(VP_WS_CONNECT_WAIT_MS))
        {
            return VP_DELIVER_RETRY;
        }

        code = vp_send_activity(item->op, item->spk_id, item->nick);
        if (code == VP_CODE_OK)
        {
            item->targets &= (uint8_t)(~VP_TARGET_JOY);
        }
        else if (code == VP_CODE_SPK_NOT_FOUND && item->op != VP_OP_RENAME)
        {
            item->targets &= (uint8_t)(~VP_TARGET_JOY);   /* 云端已无，视为成功 */
        }
        else if (code == VP_CODE_SPK_NOT_FOUND)
        {
            vp_apply_rename_spk_missing(item);
            return VP_DELIVER_DROP;
        }
        else if (code == VP_CODE_NICK_DUP || code == VP_CODE_NICK_INVALID)
        {
            vp_apply_nick_rejected(item);
            return VP_DELIVER_DROP;
        }
        else
        {
            joyinside_log_warn("声纹[同步]: %s 上行失败 code=%d（%s），按退避重试",
                               vp_op_name(item->op), code, vp_code_name(code));
            return VP_DELIVER_RETRY;
        }
    }

    return (item->targets == 0) ? VP_DELIVER_DONE : VP_DELIVER_RETRY;
}

static uint32_t vp_backoff_ms(uint8_t retry)
{
    uint32_t ms = VP_FLUSH_BACKOFF_MIN_MS;
    int i;

    if (retry > VP_FLUSH_RETRY_MAX)
    {
        return VP_FLUSH_RETRY_SLOW_MS;
    }
    for (i = 1; i < (int)retry; i++)
    {
        ms <<= 1;
    }
    return (ms > VP_FLUSH_BACKOFF_MAX_MS) ? VP_FLUSH_BACKOFF_MAX_MS : ms;
}

static void vp_outbox_flush(void)
{
    int guard;

    for (guard = 0; guard < VP_OUTBOX_MAX + 2; guard++)
    {
        vp_pending_t item;
        int64_t now;
        int idx = -1;
        int i;
        int ret;

        if (vp_resetting())
        {
            return;
        }

        now = vp_now_ms();
        vp_lock();
        for (i = 0; i < VP_OUTBOX_MAX; i++)
        {
            vp_pending_t *p = &vp_store()->out.items[i];

            if (p->op == VP_OP_NONE || g_next_try_ms[i] > now)
            {
                continue;
            }
            /* 仅剩 JoyInside 待投递但当前无网/平台未连：静默挂起，不反复建连也不写 Flash */
            if ((p->targets & VP_TARGET_MCU) == 0 && (p->targets & VP_TARGET_JOY) != 0 &&
                !vp_can_reach_joy())
            {
                continue;
            }
            /* 已被同槽位更新的操作取代，直接丢掉 */
            if (p->slot >= 1 && p->slot <= VP_SLOT_MAX && p->seq < g_flushed_seq[p->slot - 1])
            {
                memset(p, 0, sizeof(*p));
                if (vp_store()->out.cnt > 0)
                {
                    vp_store()->out.cnt--;
                }
                g_next_try_ms[i] = 0;
                vp_store_save();
                continue;
            }
            item = *p;
            idx = i;
            break;
        }
        vp_unlock();

        if (idx < 0)
        {
            return;
        }

        ret = vp_delivery_run(&item);   /* 网络往返可能 3 s，期间不持锁 */

        vp_lock();
        vp_pending_t *p = &vp_store()->out.items[idx];
        if (p->op == VP_OP_NONE || p->seq != item.seq)
        {
            vp_unlock();                /* 期间被合并覆盖，交给下一轮 */
            continue;
        }
        if (ret == VP_DELIVER_DONE)
        {
            if (item.slot >= 1 && item.slot <= VP_SLOT_MAX)
            {
                g_flushed_seq[item.slot - 1] = item.seq;
            }
            joyinside_log_info("声纹[同步]: 销账 %s seq=%u（发件箱剩 %d 条）",
                               vp_op_name(item.op), item.seq, (int)vp_store()->out.cnt - 1);
            memset(p, 0, sizeof(*p));
            if (vp_store()->out.cnt > 0)
            {
                vp_store()->out.cnt--;
            }
            g_next_try_ms[idx] = 0;
            vp_store_save();
        }
        else if (ret == VP_DELIVER_DROP)
        {
            joyinside_log_warn("声纹[同步]: 放弃 %s seq=%u（云端终态拒绝，不再重试）",
                               vp_op_name(item.op), item.seq);
            memset(p, 0, sizeof(*p));
            if (vp_store()->out.cnt > 0)
            {
                vp_store()->out.cnt--;
            }
            g_next_try_ms[idx] = 0;
            vp_store_save();
        }
        else if (ret == VP_DELIVER_DEFER)
        {
            if (p->targets != item.targets)
            {
                p->targets = item.targets;
                vp_store_save();
            }
            g_next_try_ms[idx] = 0;
            joyinside_log_info("声纹[同步]: %s seq=%u 网络或平台未就绪，挂起待联网同步",
                               vp_op_name(item.op), item.seq);
        }
        else
        {
            p->targets = item.targets;
            p->retry++;
            g_next_try_ms[idx] = now + (int64_t)vp_backoff_ms(p->retry);
            joyinside_log_warn("声纹[同步]: %s seq=%u 第%d次未完成，%u ms 后重试",
                               vp_op_name(item.op), item.seq, p->retry,
                               (unsigned)vp_backoff_ms(p->retry));
            vp_store_save();
        }
        vp_unlock();
    }
}

/* 平台连接建立后清零退避并自查发件箱，有待同步项时由紧随其后的 vp_outbox_flush() 立即补发 */
static void vp_outbox_reset_backoff(void)
{
    bool has_pending = false;
    int i;

    vp_lock();
    for (i = 0; i < VP_OUTBOX_MAX; i++)
    {
        g_next_try_ms[i] = 0;
        if (vp_store()->out.items[i].op != VP_OP_NONE)
        {
            vp_store()->out.items[i].retry = 0;
            has_pending = true;
        }
    }
    vp_unlock();

    if (has_pending)
    {
        joyinside_log_info("声纹[同步]: 平台已就绪，自查发件箱开始补同步");
    }
}

static void vp_handle_ws_up(void)
{
    /* 离线恢复出厂留下的标志：联网后优先补发 CLEAR，成功再删标志 */
    if (vp_clear_flag_exists())
    {
        if (!vp_table_is_empty())
        {
            /* 本地已经重新注册出声纹：此时再发 CLEAR 会把新数据一起删掉，只能放弃该标志 */
            vp_clear_flag_clear();
            joyinside_log_warn("声纹[同步]: drop stale vp_clr flag, local table not empty");
        }
        else
        {
            int code = vp_send_activity(VP_OP_CLEAR, NULL, NULL);

            if (code == VP_CODE_OK || code == VP_CODE_SPK_NOT_FOUND)
            {
                vp_clear_flag_clear();
                joyinside_log_info("声纹[同步]: deferred factory CLEAR sent");
            }
            else
            {
                joyinside_log_warn("声纹[同步]: deferred factory CLEAR failed(%d), keep flag", code);
            }
        }
    }

    if (g_need_rebuild)
    {
        /* 表损坏：先让 APP 看到空表，再向云端拉一次列表重建 */
        vp_xiot_notify_all();
        vp_request_spk_list();
        g_need_rebuild = false;
    }

    vp_outbox_reset_backoff();
    joyinside_cloud_timer_reset();
}

static void vp_handle_xiot_up(void)
{
    if (vp_dirty_get() != 0)
    {
        vp_xiot_notify_all();
    }
    vp_outbox_reset_backoff();
}

void vp_on_ws_connected(void)
{
    vp_msg_t msg;

    vp_ws_conn_signal();    /* 唤醒正在等按需建连的流程 */

    memset(&msg, 0, sizeof(msg));
    msg.type = VP_MSG_WS_UP;
    vp_msg_post(&msg);
}

void vp_on_xiot_connected(void)
{
    vp_msg_t msg;

    memset(&msg, 0, sizeof(msg));
    msg.type = VP_MSG_XIOT_UP;
    vp_msg_post(&msg);
}

/**
 * @brief 恢复出厂前清空本地声纹
 *
 * system_reset() 是逐 key 删，不擦整块 NVS，所以必须在这里显式处理：
 * 先停 worker 再清 RAM，在线则同步发 CLEAR，离线/失败写 vp_clr 标志，
 * 等下次连上 JoyInside 由 vp_handle_ws_up() 补发。
 */
void vp_on_factory_reset(void)
{
    uint8_t one = 1;
    bool cleared = false;

    vp_set_resetting(true);

    /* 拿锁等 worker 当前这一轮结束，避免迟到的落盘把表又写回来 */
    vp_lock();
    vp_table_clear();
    memset(vp_store()->out.items, 0, sizeof(vp_store()->out.items));
    vp_store()->out.cnt = 0;
    vp_store()->dirty_piid_mask = 0;
    vp_unlock();

    if (joyinside_cloud_is_connected())
    {
        int code = vp_send_activity(VP_OP_CLEAR, NULL, NULL);
        cleared = (code == VP_CODE_OK || code == VP_CODE_SPK_NOT_FOUND);
        joyinside_log_info("声纹[同步]: factory reset CLEAR ret %d", code);
    }

    (void)joyinside_kv_del(VP_KV_STORE);

    if (cleared)
    {
        vp_clear_flag_clear();
        return;
    }

    if (joyinside_kv_set(VP_KV_CLEAR_FLAG, &one, sizeof(one)) != 0)
    {
        joyinside_log_err("声纹[同步]: write vp_clr flag failed");
    }
    joyinside_log_warn("声纹[同步]: factory reset offline, CLEAR deferred to next ws connect");
}

static void vp_msg_dispatch(const vp_msg_t *msg)
{
    switch (msg->type)
    {
    case VP_MSG_JOY_UPSERT:
        vp_handle_joy_upsert(msg->spk_id, msg->nick);
        break;
    case VP_MSG_MCU_DELETE:
        vp_handle_mcu_delete(msg->data, msg->len);
        break;
    case VP_MSG_MCU_RENAME:
        vp_handle_mcu_rename(msg->data, msg->len);
        break;
    case VP_MSG_WS_UP:
        vp_handle_ws_up();
        break;
    case VP_MSG_XIOT_UP:
        vp_handle_xiot_up();
        break;
    case VP_MSG_TABLE_REBUILT:
        vp_xiot_notify_all();
        break;
    case VP_MSG_NONE:
    default:
        break;
    }
}

static void vp_worker_task(void *arg)
{
    vp_msg_t msg;

    (void)arg;
    while (1)
    {
        if (xQueueReceive(g_msg_queue, &msg, pdMS_TO_TICKS(VP_WORKER_TICK_MS)) == pdTRUE)
        {
            if (!vp_resetting())
            {
                vp_msg_dispatch(&msg);
            }
        }
        if (!vp_resetting())
        {
            vp_outbox_flush();
        }
    }
}

int vp_sync_init(void)
{
    int i;

    for (i = 0; i < VP_OUTBOX_MAX; i++)
    {
        g_next_try_ms[i] = 0;
    }
    memset(g_flushed_seq, 0, sizeof(g_flushed_seq));

    g_ws_conn_sem = xSemaphoreCreateBinary();
    g_msg_queue = xQueueCreate(VP_MSG_QUEUE_LEN, sizeof(vp_msg_t));
    if (g_ws_conn_sem == NULL || g_msg_queue == NULL)
    {
        joyinside_log_err("声纹[同步]: create sync objects failed");
        return -1;
    }
    return 0;
}

int vp_init(void)
{
    int load_ret;

    if (vp_sync_init() != 0)
    {
        return -1;
    }

    load_ret = vp_db_init();
    if (load_ret < 0)
    {
        g_need_rebuild = true;
    }

    if (vp_joy_init() != 0)
    {
        return -1;
    }

    if (xTaskCreatePinnedToCoreWithCaps(vp_worker_task, "vp_work", VP_WORKER_STACK, NULL,
                                        VP_WORKER_PRIO, NULL, tskNO_AFFINITY,
                                        MALLOC_CAP_INTERNAL) != pdPASS)
    {
        joyinside_log_err("声纹[同步]: create worker failed");
        return -1;
    }

    joyinside_log_info("声纹[同步]: init done, store load=%d", load_ret);
    return 0;
}
