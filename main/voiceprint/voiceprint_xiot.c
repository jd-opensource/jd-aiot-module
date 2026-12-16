/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

/*
 * 物模型侧（siid=154）：属性读/写、变化与全量上报、方法调用。
 *
 * 上报口径：
 *   - 属性读：piid 2..11 返回 STRING，必须 strdup（protocol_result_release() 会 free）；
 *   - 变化上报 change（0x0301 语义）；连上 XIOT 时由 module_propites_notify() 走 notify 全量；
 *   - XIOT 离线不排队，只置 dirty_piid_mask，重连后全量补。
 */

#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"

#include "cloud.h"
#include "xcp_client.h"
#include "object_model.h"
#include "joyinside_log.h"
#include "joyinside_global.h"

#include "voiceprint.h"

#define VP_PROP_NOT_SUPPORT     (-4)
#define VP_PROP_RANGE_ERR       (-5)

/* piid 2..11 对应槽位 0..4：偶数 piid 是标识，奇数 piid 是昵称 */
static int vp_piid_to_slot(int piid)
{
    if (piid < VP_PROP_ID_1 || piid > VP_PROP_NICK_5)
    {
        return -1;
    }
    return (piid - VP_PROP_ID_1) / 2;
}

static bool vp_piid_is_nick(int piid)
{
    return ((piid % 2) != 0);
}

static uint16_t vp_piid_bit(int piid)
{
    if (piid < VP_PROP_ID_1 || piid > VP_PROP_NICK_5)
    {
        return 0;
    }
    return (uint16_t)(1u << (piid - VP_PROP_ID_1));
}

static void vp_set_prop_failed(xiot_prop_result_t *result, int status, const char *desc)
{
    result->status = status;
    result->description = desc;
    result->val.type = XIOT_PROPERTY_TYPE_UNKOWN;
}

/* 组一次 change/notify：值取自当前表快照，STRING 用 strdup */
static bool vp_xiot_send_props(int prop_count, const int *piids, bool is_notify)
{
    xiot_prop_info_t *infos;
    xiot_prop_val_t *vals;
    char ids[XIOT_CLOUD_MSG_ID_STRING_SIZE] = {0};
    cJSON *msg = NULL;
    bool ok = false;
    int i;

    if (prop_count <= 0 || piids == NULL)
    {
        return false;
    }

    infos = heap_caps_calloc((size_t)prop_count, sizeof(xiot_prop_info_t), MALLOC_CAP_SPIRAM);
    vals = heap_caps_calloc((size_t)prop_count, sizeof(xiot_prop_val_t), MALLOC_CAP_SPIRAM);
    if (infos == NULL || vals == NULL)
    {
        joyinside_log_err("声纹[XIOT]: alloc xiot property arrays failed");
        if (infos != NULL)
        {
            heap_caps_free(infos);
        }
        if (vals != NULL)
        {
            heap_caps_free(vals);
        }
        return false;
    }

    vp_lock();
    for (i = 0; i < prop_count; i++)
    {
        int piid = piids[i];
        int slot = vp_piid_to_slot(piid);
        const char *text = "";

        if (slot < 0)
        {
            continue;
        }
        if (vp_slot_is_used(slot))
        {
            text = vp_piid_is_nick(piid) ? vp_store()->db.slots[slot].nick
                                         : vp_store()->db.slots[slot].spk_id;
        }
        infos[i].did = did_get() ? did_get() : "@@@@@@@@";
        infos[i].siid = SRV_VOICEPRINT_ID;
        infos[i].piid = (uint16_t)piid;
        vals[i].type = XIOT_PROPERTY_TYPE_STRING;
        vals[i].s = strdup(text);

        /* change 是用户动作，逐项打 info；notify 是全量快照，逐项降为 debug 只留一条汇总 */
        if (is_notify)
        {
            joyinside_log_debug("声纹[XIOT]: notify piid%d(槽%d%s)=\"%s\"（%dB）",
                                piid, slot + 1, vp_piid_is_nick(piid) ? "昵称" : "标识",
                                text, (int)strlen(text));
        }
        else
        {
            joyinside_log_info("声纹[XIOT]: → change piid%d(槽%d%s)=\"%s\"（%dB）",
                               piid, slot + 1, vp_piid_is_nick(piid) ? "昵称" : "标识",
                               text, (int)strlen(text));
        }
    }
    vp_unlock();

    xcp_client_get_packet_id(get_xcp_client_ctx(), ids);
    if (is_notify)
    {
        msg = xiot_property_notify_message_create(ids, infos, vals, prop_count);
    }
    else
    {
        msg = xiot_property_change_message_create(ids, infos, vals, prop_count);
    }
    if (msg != NULL)
    {
        ok = (xcp_client_send(get_xcp_client_ctx(), msg) != -1);
        cJSON_Delete(msg);
    }
    if (is_notify)
    {
        joyinside_log_info("声纹[XIOT]: → notify 全量 %d 项（piid %d..%d）%s",
                           prop_count, (prop_count > 0) ? piids[0] : 0,
                           (prop_count > 0) ? piids[prop_count - 1] : 0,
                           ok ? "发送成功" : "发送失败");
    }
    else
    {
        joyinside_log_info("声纹[XIOT]: → change %d 项 %s", prop_count, ok ? "发送成功" : "发送失败");
    }

    for (i = 0; i < prop_count; i++)
    {
        if (vals[i].type == XIOT_PROPERTY_TYPE_STRING && vals[i].s != NULL)
        {
            free(vals[i].s);
            vals[i].s = NULL;
        }
    }
    heap_caps_free(infos);
    heap_caps_free(vals);
    return ok;
}

void vp_xiot_read(int piid, xiot_prop_result_t *result)
{
    int slot;
    const char *text = "";

    if (result == NULL)
    {
        return;
    }

    slot = vp_piid_to_slot(piid);
    if (slot < 0)
    {
        /* piid=1 只作 aiid=1 的入参，不单独上报（Q4） */
        joyinside_log_info("声纹[XIOT]: ← APP 读 piid=%d 不支持（本地回 -4）", piid);
        vp_set_prop_failed(result, VP_PROP_NOT_SUPPORT, "Not support the property.");
        return;
    }

    vp_lock();
    if (vp_slot_is_used(slot))
    {
        text = vp_piid_is_nick(piid) ? vp_store()->db.slots[slot].nick
                                     : vp_store()->db.slots[slot].spk_id;
    }
    /* 读回调必须交堆内存：释放路径会 free(val->s)，不能指向槽位内部数组 */
    result->val.s = strdup(text);
    vp_unlock();

    joyinside_log_info("声纹[XIOT]: ← APP 读 piid%d(槽%d%s)=\"%s\"（%dB）",
                       piid, slot + 1, vp_piid_is_nick(piid) ? "昵称" : "标识",
                       text, (int)strlen(text));

    if (result->val.s == NULL)
    {
        vp_set_prop_failed(result, -1, "Out of memory.");
        return;
    }
    result->val.type = XIOT_PROPERTY_TYPE_STRING;
    result->status = 0;
    result->description = "OK";
}

void vp_xiot_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result)
{
    int slot;
    char nick[VP_NICK_MAX] = {0};
    char old_nick[VP_NICK_MAX] = {0};
    char spk_id[VP_SPK_ID_MAX] = {0};
    uint32_t base_rev = 0;
    bool ok = false;

    if (val == NULL || result == NULL)
    {
        return;
    }

    /* 只有昵称属性可写，标识属性只读，删除走方法 */
    if (!vp_piid_is_nick(piid) || vp_piid_to_slot(piid) < 0)
    {
        vp_set_prop_failed(result, VP_PROP_NOT_SUPPORT, "Not support the property.");
        return;
    }

    slot = vp_piid_to_slot(piid);
    vp_lock();
    do
    {
        if (val->type != XIOT_PROPERTY_TYPE_STRING || val->s == NULL)
        {
            break;
        }
        if (!vp_slot_is_used(slot))
        {
            break;
        }
        if (!vp_nick_ok(slot, val->s))
        {
            break;
        }

        vp_nick_trim(val->s, nick, sizeof(nick));
        snprintf(old_nick, sizeof(old_nick), "%s", vp_store()->db.slots[slot].nick);
        snprintf(spk_id, sizeof(spk_id), "%s", vp_store()->db.slots[slot].spk_id);
        vp_slot_set_nick(slot, nick);
        base_rev = vp_store()->db.slots[slot].rev;
        vp_store_save();
        ok = true;
    } while (0);
    vp_unlock();

    if (!ok)
    {
        joyinside_log_warn("声纹[XIOT]: ← APP 改昵称被本地拒绝 piid=%d（空槽/类型不符/格式非法/重名）",
                           piid);
        vp_set_prop_failed(result, VP_PROP_RANGE_ERR, "Invalid nickname.");
        return;
    }

    joyinside_log_info("声纹[XIOT]: ← APP 改昵称 槽%d \"%s\"→\"%s\"（%dB），已落盘并入队",
                       slot + 1, old_nick, nick, (int)strlen(nick));

    /* 本地先行：1 s 的属性写窗口装不下 WS 往返，云端异步对齐 */
    vp_enqueue(VP_OP_RENAME, slot + 1, VP_TARGET_JOY | VP_TARGET_MCU, spk_id, nick, old_nick, base_rev);

    result->status = 0;
    result->description = "OK";
}

/**
 * @brief 变化上报
 *
 * 在线立即发 change；离线只置脏位，等 XIOT 重连后全量 notify 补上，
 * 不依赖 3 小时周期的全量上报。
 */
void vp_xiot_change(int prop_count, int piids[])
{
    uint16_t mask = 0;
    int i;

    if (prop_count <= 0 || piids == NULL)
    {
        return;
    }
    for (i = 0; i < prop_count; i++)
    {
        if (vp_piid_to_slot(piids[i]) >= 0)
        {
            mask |= vp_piid_bit(piids[i]);
        }
    }
    if (mask == 0)
    {
        return;
    }

    if (joyinside_iot_cloud_is_connected() && vp_xiot_send_props(prop_count, piids, false))
    {
        vp_lock();
        if ((vp_dirty_get() & mask) != 0)
        {
            vp_dirty_clear(mask);
            vp_store_save();
        }
        vp_unlock();
        return;
    }

    vp_lock();
    if ((vp_dirty_get() & mask) != mask)
    {
        vp_dirty_set(mask);
        vp_store_save();
    }
    vp_unlock();
}

void vp_xiot_notify_all(void)
{
    int piids[SRV_VOICEPRINT_PROP_COUNT];
    int i;
    bool ok;

    if (!joyinside_iot_cloud_is_connected())
    {
        return;
    }

    for (i = 0; i < SRV_VOICEPRINT_PROP_COUNT; i++)
    {
        piids[i] = VP_PROP_ID_1 + i;
    }
    ok = vp_xiot_send_props(SRV_VOICEPRINT_PROP_COUNT, piids, true);
    if (!ok)
    {
        joyinside_log_warn("声纹[XIOT]: notify all failed");
        return;
    }

    vp_lock();
    if (vp_dirty_get() != 0)
    {
        vp_dirty_clear((uint16_t)(0x3FFu));
        vp_store_save();
    }
    vp_unlock();
}

static xiot_prop_val_t *vp_action_find_arg(xiot_action_t *act, int piid, int type)
{
    int i;

    for (i = 0; i < act->arg_cnt; i++)
    {
        xiot_prop_arg_t *arg = act->args + i;

        if (arg->info.piid != piid)
        {
            continue;
        }
        if (arg->val_cnt <= 0 || arg->vals == NULL)
        {
            return NULL;
        }
        if (arg->vals->type != type)
        {
            return NULL;
        }
        return arg->vals;
    }
    return NULL;
}

/* aiid=1 删除单个：本地先删+落盘+入队，再让 APP 看到两个属性置空 */
static void vp_xiot_action_delete(xiot_action_t *act, xiot_action_result_t *res)
{
    xiot_prop_val_t *val;
    char spk_id[VP_SPK_ID_MAX] = {0};
    int slot;
    int piids[2];

    val = vp_action_find_arg(act, VP_PROP_CODE, XIOT_PROPERTY_TYPE_STRING);
    if (val == NULL || val->s == NULL || val->s[0] == '\0')
    {
        /* 传序号而不是 spkId 也走这里（Q7） */
        joyinside_log_warn("声纹[XIOT]: ← APP 删除方法没带 string 类型 spkId（传序号也会落这里）");
        res->status = VP_PROP_RANGE_ERR;
        res->description = "Invalid voiceprint id.";
        return;
    }
    if (strlen(val->s) >= VP_SPK_ID_MAX)
    {
        res->status = VP_PROP_RANGE_ERR;
        res->description = "Invalid voiceprint id.";
        return;
    }

    vp_lock();
    slot = vp_slot_find_by_spk(val->s);
    if (slot >= 0)
    {
        snprintf(spk_id, sizeof(spk_id), "%s", vp_store()->db.slots[slot].spk_id);
        vp_slot_delete(slot);
        vp_store_save();
    }
    vp_unlock();

    if (slot >= 0)
    {
        piids[0] = VP_PROP_ID_1 + slot * 2;
        piids[1] = VP_PROP_NICK_1 + slot * 2;
        joyinside_log_info("声纹[XIOT]: ← APP 删除 spkId=\"%s\" 命中槽%d，已删除并入队（JOY+MCU）",
                           spk_id, slot + 1);
        vp_enqueue(VP_OP_DELETE, slot + 1, VP_TARGET_JOY | VP_TARGET_MCU, spk_id, "", "", 0);
        vp_xiot_change(2, piids);
    }
    else
    {
        joyinside_log_info("声纹[XIOT]: ← APP 删除 spkId=\"%s\" 未命中，按幂等回成功", val->s);
    }

    /* 未命中同样回成功：删除是幂等的 */
    res->status = 0;
    res->description = "OK";
}

/* aiid=2 清空全部 */
static void vp_xiot_action_clear(xiot_action_result_t *res)
{
    int piids[SRV_VOICEPRINT_PROP_COUNT];
    int used_cnt = 0;
    int i;

    vp_lock();
    for (i = 0; i < VP_SLOT_MAX; i++)
    {
        if (vp_store()->db.slots[i].used != 0)
        {
            used_cnt++;
        }
    }
    vp_table_clear();
    vp_store_save();
    vp_unlock();

    joyinside_log_info("声纹[XIOT]: ← APP 清空声纹，本地清掉 %d 槽并入队 CLEAR（JOY+MCU）", used_cnt);
    vp_enqueue(VP_OP_CLEAR, 0, VP_TARGET_JOY | VP_TARGET_MCU, "", "", "", 0);

    for (i = 0; i < SRV_VOICEPRINT_PROP_COUNT; i++)
    {
        piids[i] = VP_PROP_ID_1 + i;
    }
    vp_xiot_change(SRV_VOICEPRINT_PROP_COUNT, piids);

    res->status = 0;
    res->description = "OK";
}

void vp_xiot_action(xiot_action_t *act, xiot_action_result_t *res)
{
    if (act == NULL || res == NULL)
    {
        return;
    }

    if (act->info.siid != SRV_VOICEPRINT_ID)
    {
        res->status = VP_PROP_NOT_SUPPORT;
        res->description = "Not support the action.";
        return;
    }

    if (act->info.aiid == SRV_VOICEPRINT_ACT_DELETE)
    {
        vp_xiot_action_delete(act, res);
        return;
    }
    if (act->info.aiid == SRV_VOICEPRINT_ACT_CLEAR)
    {
        vp_xiot_action_clear(res);
        return;
    }

    res->status = VP_PROP_NOT_SUPPORT;
    res->description = "Not support the action.";
}
