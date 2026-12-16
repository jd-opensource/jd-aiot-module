/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

/*
 * 串口侧：0x0420~0x0424。
 *
 * 0x0420 直接回当前表快照；0x0421/0x0422 只把 payload 拷进队列交给 worker，
 * 由 worker 做云端往返与落盘，避免占住 UART 接收任务。
 *
 * 防崩约束：调 uart_protocol_send() 发 0x0423/0x0424 时 user_data 必须传 NULL——
 * uart_send_task() 超时会把它当 protocol_result_t* 交给 protocol_result_release() 释放。
 * 通知只发一次，不等回执；0x8423/0x8424 的回调仅做日志留痕。
 */

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"

#include "joyinside_log.h"
#include "protocol.h"
#include "uart_handler.h"

#include "voiceprint.h"

/* 通知类命令只要求"发出去"，这个超时只是串口层的发送超时，不影响业务 */
#define VP_MCU_NOTIFY_TIMEOUT_MS    300

/* 日志用：把序号列表拼成 "[1,2]"，count<=0 输出 "[]" */
static void vp_mcu_slot_list_text(const uint8_t *slots, int count, char *out, int out_size)
{
    int pos = 0;
    int i;

    if (out == NULL || out_size <= 0)
    {
        return;
    }
    out[0] = '\0';
    pos += snprintf(out + pos, (size_t)(out_size - pos), "[");
    for (i = 0; i < count && pos < out_size - 1; i++)
    {
        if (i > 0)
        {
            pos += snprintf(out + pos, (size_t)(out_size - pos), ",");
        }
        pos += snprintf(out + pos, (size_t)(out_size - pos), "%u", (unsigned)slots[i]);
    }
    snprintf(out + pos, (size_t)(out_size - pos), "]");
}

/*
 * 0x0423/0x0424 是"通知"，不是请求：发一次即可，不等 MCU 回执，也不因为没收到回执而重试。
 * 回执只做日志留痕；MCU 万一带丢，可以在自己需要的时候发 0x0420 拉全表（施工文档 §7.6）。
 * user_data 必须传 NULL：uart_send_task() 超时会把它当 protocol_result_t* 释放。
 */
static void vp_mcu_ack_delete_cb(uint8_t *payload, uint16_t len, void *user_data)
{
    (void)payload;
    (void)len;
    (void)user_data;
    joyinside_log_info("声纹[串口]: 收到 MCU 的 0x8423 回执（只留痕，业务不等它）");
}

static void vp_mcu_ack_update_cb(uint8_t *payload, uint16_t len, void *user_data)
{
    (void)payload;
    (void)len;
    (void)user_data;
    joyinside_log_info("声纹[串口]: 收到 MCU 的 0x8424 回执（只留痕，业务不等它）");
}

static bool vp_mcu_notify(uint16_t cmd, uint16_t rsp_cmd, uart_rsp_cb_t ack_cb,
                          uint8_t *payload, uint16_t len)
{
    if (!uart_protocol_send(cmd, rsp_cmd, payload, len, VP_MCU_NOTIFY_TIMEOUT_MS,
                            ack_cb, NULL))
    {
        joyinside_log_warn("声纹[串口]: 0x%04X 串口发送队列满，本次通知未发出（按通知一次处理）", cmd);
        return false;
    }
    return true;
}

bool vp_mcu_notify_delete(const uint8_t *slots, int count)
{
    uint8_t payload[1 + VP_SLOT_MAX];
    char list[32] = "[]";
    uint16_t len = 0;
    int i;

    if (slots != NULL && count > 0)
    {
        if (count > VP_SLOT_MAX)
        {
            count = VP_SLOT_MAX;
        }
        payload[len++] = (uint8_t)count;
        for (i = 0; i < count; i++)
        {
            payload[len++] = slots[i];
        }
        vp_mcu_slot_list_text(slots, count, list, sizeof(list));
    }
    /* count==0 / slots==NULL 表示删除全部，payload 长度 0 */
    joyinside_log_info("声纹[串口]: → 0x0423 删除通知 %s（payload %uB，发一次不等回执）",
                       (len > 0) ? list : "全删", (unsigned)len);
    return vp_mcu_notify(PROTOCOL_CMD_VOICEPRINT_DELETE_NOTIFY,
                         PROTOCOL_CMD_VOICEPRINT_DELETE_NOTIFY_RSP, vp_mcu_ack_delete_cb,
                         payload, len);
}

bool vp_mcu_notify_update(int slot, const char *nick)
{
    uint8_t payload[2 + VP_NICK_MAX];
    int nick_len = (nick != NULL) ? (int)strlen(nick) : 0;

    if (nick_len > VP_NICK_BYTE_MAX)
    {
        nick_len = VP_NICK_BYTE_MAX;
    }
    payload[0] = (uint8_t)slot;
    payload[1] = (uint8_t)nick_len;
    if (nick_len > 0)
    {
        memcpy(&payload[2], nick, (size_t)nick_len);
    }
    joyinside_log_info("声纹[串口]: → 0x0424 更新通知 槽%d 昵称=\"%s\"（%dB，payload %uB，发一次不等回执）",
                       slot, (nick != NULL) ? nick : "", nick_len, (unsigned)(2 + nick_len));
    return vp_mcu_notify(PROTOCOL_CMD_VOICEPRINT_UPDATE_NOTIFY,
                         PROTOCOL_CMD_VOICEPRINT_UPDATE_NOTIFY_RSP, vp_mcu_ack_update_cb,
                         payload,
                         (uint16_t)(2 + nick_len));
}

void vp_mcu_reply_delete(const uint8_t *slots, int count)
{
    uint8_t payload[1 + VP_SLOT_MAX];
    char list[32] = "[]";
    uint16_t len = 0;
    int i;

    if (slots != NULL && count > 0)
    {
        if (count > VP_SLOT_MAX)
        {
            count = VP_SLOT_MAX;
        }
        payload[len++] = (uint8_t)count;
        for (i = 0; i < count; i++)
        {
            payload[len++] = slots[i];
        }
        vp_mcu_slot_list_text(slots, count, list, sizeof(list));
    }
    else
    {
        payload[len++] = 0;
    }
    if (count > 0)
    {
        joyinside_log_info("声纹[串口]: ← 0x8421 已删除 %d 个 %s（payload %uB）",
                           count, list, (unsigned)len);
    }
    else
    {
        joyinside_log_info("声纹[串口]: ← 0x8421 已删除 0 个（序号越界/空槽全部跳过）");
    }
    uart_protocol_raw_send(PROTOCOL_CMD_VOICEPRINT_DELETE_RSP, payload, len);
}

void vp_mcu_reply_rename(uint8_t result)
{
    uint8_t payload[1];

    payload[0] = result;
    joyinside_log_info("声纹[串口]: ← 0x8422 结果=%u（0 成功 / 1 失败）", (unsigned)result);
    uart_protocol_raw_send(PROTOCOL_CMD_VOICEPRINT_RENAME_RSP, payload, 1);
}

/**
 * @brief 0x0420 声纹查询
 *
 * 固定回 5 组（数量=组数 5，不是已注册数），空槽的 ID 长度与昵称长度都填 0，
 * MCU 用数组下标定位槽位。
 */
void vp_mcu_query(uint8_t *data, uint16_t len, void *user_data)
{
    uint8_t payload[1 + VP_SLOT_MAX * (1 + VP_SPK_ID_MAX + 1 + VP_NICK_MAX)];
    int offset = 0;
    int used_cnt = 0;
    int empty_cnt = 0;
    int i;

    (void)data;
    (void)len;
    (void)user_data;

    joyinside_log_info("声纹[串口]: ← 收到 0x0420 查询，按固定 5 组应答（数量字段=组数）");
    payload[offset++] = VP_SLOT_MAX;

    vp_lock();
    for (i = 0; i < VP_SLOT_MAX; i++)
    {
        vp_slot_t *slot = &vp_store()->db.slots[i];
        int id_len = 0;
        int nick_len = 0;

        if (slot->used != 0)
        {
            id_len = (int)strlen(slot->spk_id);
            if (id_len > VP_SPK_ID_MAX)
            {
                id_len = VP_SPK_ID_MAX;
            }
            nick_len = (int)strlen(slot->nick);
            if (nick_len > VP_NICK_MAX)
            {
                nick_len = VP_NICK_MAX;
            }
            used_cnt++;
            joyinside_log_info("声纹[串口]:     槽%d id=\"%s\"（%dB）昵称=\"%s\"（%dB）",
                               i + 1, slot->spk_id, id_len, slot->nick, nick_len);
        }
        else
        {
            empty_cnt++;
        }

        payload[offset++] = (uint8_t)id_len;
        if (id_len > 0)
        {
            memcpy(&payload[offset], slot->spk_id, (size_t)id_len);
            offset += id_len;
        }
        payload[offset++] = (uint8_t)nick_len;
        if (nick_len > 0)
        {
            memcpy(&payload[offset], slot->nick, (size_t)nick_len);
            offset += nick_len;
        }
    }
    vp_unlock();

    joyinside_log_info("声纹[串口]: → 0x8420 应答 %uB（已用 %d 槽，空槽 %d 个）",
                       (unsigned)offset, used_cnt, empty_cnt);
    uart_protocol_raw_send(PROTOCOL_CMD_VOICEPRINT_QUERY_RSP, payload, (uint16_t)offset);
}

void vp_mcu_delete(uint8_t *data, uint16_t len, void *user_data)
{
    vp_msg_t msg;
    char list[32] = "[]";

    (void)user_data;

    if (len == 0 || data == NULL)
    {
        joyinside_log_info("声纹[串口]: ← 收到 0x0421 删除请求：全删（len=0）");
    }
    else
    {
        int count = (int)data[0];

        if (count > (int)len - 1)
        {
            count = (int)len - 1;
        }
        if (count > VP_SLOT_MAX)
        {
            count = VP_SLOT_MAX;
        }
        vp_mcu_slot_list_text(&data[1], count, list, sizeof(list));
        joyinside_log_info("声纹[串口]: ← 收到 0x0421 删除请求：%d 个 %s（len=%u）",
                           count, list, (unsigned)len);
    }

    memset(&msg, 0, sizeof(msg));
    msg.type = VP_MSG_MCU_DELETE;
    if (len > VP_MSG_DATA_MAX)
    {
        len = VP_MSG_DATA_MAX;
    }
    msg.len = (uint8_t)len;
    if (len > 0 && data != NULL)
    {
        memcpy(msg.data, data, (size_t)len);
    }
    vp_msg_post(&msg);
}

void vp_mcu_rename(uint8_t *data, uint16_t len, void *user_data)
{
    vp_msg_t msg;

    (void)user_data;

    if (len >= 2)
    {
        int show_len = (int)data[1];

        if (show_len > (int)len - 2)
        {
            show_len = (int)len - 2;
        }
        joyinside_log_info("声纹[串口]: ← 收到 0x0422 改名请求：槽%u 昵称长度=%u 昵称=\"%.*s\"（len=%u）",
                           (unsigned)data[0], (unsigned)data[1],
                           show_len, (const char *)&data[2], (unsigned)len);
    }
    else
    {
        joyinside_log_warn("声纹[串口]: ← 收到 0x0422 改名请求但长度不足（len=%u）", (unsigned)len);
    }

    memset(&msg, 0, sizeof(msg));
    msg.type = VP_MSG_MCU_RENAME;
    if (len > VP_MSG_DATA_MAX)
    {
        len = VP_MSG_DATA_MAX;
    }
    msg.len = (uint8_t)len;
    if (len > 0 && data != NULL)
    {
        memcpy(msg.data, data, (size_t)len);
    }
    vp_msg_post(&msg);
}
