/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

/*
 * 声纹表与持久化：5 个槽位的主键表 + 发件箱 + 脏位图，合并成一个 NVS blob。
 * 所有 RAM 读写都必须持 vp_lock()；落盘统一走 vp_store_save()。
 */

#include <stdio.h>
#include <string.h>
#include <stddef.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "joyinside_kv.h"
#include "joyinside_log.h"

#include "voiceprint.h"

#define VP_STORE_MAGIC  0x56503031u     /* "VP01" */
#define VP_STORE_VERSION    1

#define VP_DB_VERSION       1
#define VP_OUTBOX_VERSION   1

static vp_store_t g_store;
static SemaphoreHandle_t g_lock = NULL;

static uint16_t vp_crc16(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFF;
    size_t i;
    int bit;

    for (i = 0; i < len; i++)
    {
        crc ^= (uint16_t)data[i] << 8;
        for (bit = 0; bit < 8; bit++)
        {
            if ((crc & 0x8000) != 0)
            {
                crc = (uint16_t)((crc << 1) ^ 0x1021);
            }
            else
            {
                crc = (uint16_t)(crc << 1);
            }
        }
    }
    return crc;
}

/* 表与发件箱回到初始状态，magic/version 等头部保持不变 */
static void vp_store_reset_body(void)
{
    memset(&g_store.db, 0, sizeof(g_store.db));
    g_store.db.version = VP_DB_VERSION;
    g_store.db.slot_cnt = VP_SLOT_MAX;
    g_store.db.next_rev = 1;

    memset(&g_store.out, 0, sizeof(g_store.out));
    g_store.out.version = VP_OUTBOX_VERSION;
    g_store.out.cnt = 0;

    g_store.dirty_piid_mask = 0;
    g_store.next_seq = 1;
}

static void vp_store_fill_default(void)
{
    memset(&g_store, 0, sizeof(g_store));
    g_store.magic = VP_STORE_MAGIC;
    g_store.version = VP_STORE_VERSION;
    vp_store_reset_body();
}

void vp_lock(void)
{
    if (g_lock)
    {
        xSemaphoreTakeRecursive(g_lock, portMAX_DELAY);
    }
}

void vp_unlock(void)
{
    if (g_lock)
    {
        xSemaphoreGiveRecursive(g_lock);
    }
}

vp_store_t *vp_store(void)
{
    return &g_store;
}

int vp_store_save(void)
{
    g_store.crc16 = vp_crc16((const uint8_t *)&g_store, offsetof(vp_store_t, crc16));
    if (joyinside_kv_set(VP_KV_STORE, &g_store, sizeof(g_store)) != 0)
    {
        joyinside_log_err("声纹[存储]: save vp_store failed");
        return -1;
    }
    return 0;
}

/**
 * @brief 加载声纹 blob
 *
 * 结构头或 crc16 不匹配时整表丢弃并留空，由 §7.4 的云端重建路径兜底。
 * 返回 0 表示加载了有效数据，1 表示空表（首次上电），-1 表示数据损坏已被丢弃。
 */
int vp_db_init(void)
{
    vp_store_t tmp;
    int len = (int)sizeof(tmp);
    int err;

    if (g_lock == NULL)
    {
        g_lock = xSemaphoreCreateRecursiveMutex();
        if (g_lock == NULL)
        {
            joyinside_log_err("声纹[存储]: create lock failed");
            return -1;
        }
    }

    vp_store_fill_default();
    memset(&tmp, 0, sizeof(tmp));

    err = joyinside_kv_get(VP_KV_STORE, &tmp, &len);
    if (err != 0)
    {
        joyinside_log_info("声纹[存储]: no store yet, init empty table");
        return 1;
    }
    if (len != (int)sizeof(vp_store_t))
    {
        joyinside_log_err("声纹[存储]: store size %d mismatch(%d), drop it",
                          len, (int)sizeof(vp_store_t));
        return -1;
    }
    if (tmp.magic != VP_STORE_MAGIC || tmp.version != VP_STORE_VERSION)
    {
        joyinside_log_err("声纹[存储]: store magic/version invalid, drop it");
        return -1;
    }
    if (tmp.crc16 != vp_crc16((const uint8_t *)&tmp, offsetof(vp_store_t, crc16)))
    {
        joyinside_log_err("声纹[存储]: store crc mismatch, drop it");
        return -1;
    }

    vp_lock();
    g_store = tmp;
    if (g_store.db.slot_cnt != VP_SLOT_MAX)
    {
        g_store.db.slot_cnt = VP_SLOT_MAX;
    }
    vp_unlock();

    joyinside_log_info("声纹[存储]: store loaded, %d pending", (int)g_store.out.cnt);
    return 0;
}

int vp_slot_find_by_spk(const char *spk_id)
{
    int i;

    if (spk_id == NULL || spk_id[0] == '\0')
    {
        return -1;
    }
    for (i = 0; i < VP_SLOT_MAX; i++)
    {
        if (g_store.db.slots[i].used == 0)
        {
            continue;
        }
        if (strcmp(g_store.db.slots[i].spk_id, spk_id) == 0)
        {
            return i;
        }
    }
    return -1;
}

int vp_slot_alloc(void)
{
    int i;

    for (i = 0; i < VP_SLOT_MAX; i++)
    {
        if (g_store.db.slots[i].used == 0)
        {
            return i;
        }
    }
    return -1;
}

bool vp_slot_is_used(int slot)
{
    if (slot < 0 || slot >= VP_SLOT_MAX)
    {
        return false;
    }
    return (g_store.db.slots[slot].used != 0);
}

void vp_slot_fill(int slot, const char *spk_id, const char *nick)
{
    vp_slot_t *item;

    if (slot < 0 || slot >= VP_SLOT_MAX)
    {
        return;
    }
    item = &g_store.db.slots[slot];
    item->used = 1;
    snprintf(item->spk_id, sizeof(item->spk_id), "%s", (spk_id != NULL) ? spk_id : "");
    snprintf(item->nick, sizeof(item->nick), "%s", (nick != NULL) ? nick : "");
    item->rev = ++g_store.db.next_rev;
}

void vp_slot_set_nick(int slot, const char *nick)
{
    if (slot < 0 || slot >= VP_SLOT_MAX)
    {
        return;
    }
    snprintf(g_store.db.slots[slot].nick, sizeof(g_store.db.slots[slot].nick), "%s",
             (nick != NULL) ? nick : "");
    g_store.db.slots[slot].rev = ++g_store.db.next_rev;
}

void vp_slot_delete(int slot)
{
    if (slot < 0 || slot >= VP_SLOT_MAX)
    {
        return;
    }
    memset(&g_store.db.slots[slot], 0, sizeof(vp_slot_t));
}

void vp_table_clear(void)
{
    memset(g_store.db.slots, 0, sizeof(g_store.db.slots));
}

void vp_nick_trim(const char *in, char *out, int out_size)
{
    const char *start;
    const char *end;
    int len;

    if (out == NULL || out_size <= 0)
    {
        return;
    }
    out[0] = '\0';
    if (in == NULL)
    {
        return;
    }

    start = in;
    while (*start == ' ')
    {
        start++;
    }
    end = start + strlen(start);
    while (end > start && *(end - 1) == ' ')
    {
        end--;
    }

    len = (int)(end - start);
    if (len > out_size - 1)
    {
        len = out_size - 1;
    }
    memcpy(out, start, len);
    out[len] = '\0';
}

/* 返回 UTF-8 字符数；-1 表示编码非法 */
static int vp_utf8_char_count(const char *text, int byte_len)
{
    int count = 0;
    int i = 0;

    while (i < byte_len)
    {
        unsigned char c = (unsigned char)text[i];
        int need;
        int k;

        if (c < 0x80)
        {
            need = 1;
        }
        else if ((c & 0xE0) == 0xC0)
        {
            need = 2;
        }
        else if ((c & 0xF0) == 0xE0)
        {
            need = 3;
        }
        else if ((c & 0xF8) == 0xF0)
        {
            need = 4;
        }
        else
        {
            return -1;
        }
        if (i + need > byte_len)
        {
            return -1;
        }
        for (k = 1; k < need; k++)
        {
            if (((unsigned char)text[i + k] & 0xC0) != 0x80)
            {
                return -1;
            }
        }
        i += need;
        count++;
    }
    return count;
}

/**
 * @brief 昵称格式与唯一性校验（调用方持锁）
 *
 * APP 属性写与 MCU 0x0422 共用同一口径：去首尾空格后 UTF-8 合法、1~12 字符、
 * 字节数 ≤36、不得与其它槽重名。空串只在云端首次注册时允许，改名一律拒绝。
 */
bool vp_nick_ok(int slot, const char *nick)
{
    char trimmed[VP_NICK_MAX] = {0};
    int byte_len;
    int char_cnt;
    int i;

    if (nick == NULL)
    {
        return false;
    }

    vp_nick_trim(nick, trimmed, sizeof(trimmed));
    byte_len = (int)strlen(trimmed);
    if (byte_len <= 0 || byte_len > VP_NICK_BYTE_MAX)
    {
        return false;
    }

    char_cnt = vp_utf8_char_count(trimmed, byte_len);
    if (char_cnt < 1 || char_cnt > VP_NICK_CHAR_MAX)
    {
        return false;
    }

    for (i = 0; i < VP_SLOT_MAX; i++)
    {
        if (i == slot || g_store.db.slots[i].used == 0)
        {
            continue;
        }
        if (strcmp(g_store.db.slots[i].nick, trimmed) == 0)
        {
            joyinside_log_warn("声纹[存储]: nickname duplicated with slot %d", i + 1);
            return false;
        }
    }
    return true;
}

uint32_t vp_alloc_seq(void)
{
    if (g_store.next_seq == 0)
    {
        g_store.next_seq = 1;
    }
    return g_store.next_seq++;
}

void vp_dirty_set(uint16_t mask)
{
    g_store.dirty_piid_mask |= mask;
}

void vp_dirty_clear(uint16_t mask)
{
    g_store.dirty_piid_mask &= (uint16_t)(~mask);
}

uint16_t vp_dirty_get(void)
{
    return g_store.dirty_piid_mask;
}
