/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef __VOICEPRINT_H__
#define __VOICEPRINT_H__

#include <stdint.h>
#include <stdbool.h>

#include "cJSON.h"
#include "xiot_protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VP_SLOT_MAX         5
#define VP_SPK_ID_MAX       32      /* spkId 预留 32 字节，云端当前形如 "spk_01" */
#define VP_NICK_MAX         48      /* 12 个汉字 UTF-8 = 36 字节，留余量 */
#define VP_OUTBOX_MAX       8

#define VP_NICK_CHAR_MAX    12      /* 昵称字符数（非字节数）上限 */
#define VP_NICK_BYTE_MAX    36      /* 12 个汉字 UTF-8 为 36 字节 */

/* 单 key 存下 表+发件箱+脏位图；vp_clr 是"离线恢复出厂、下次联网补发 CLEAR"的标志 */
#define VP_KV_STORE         "vp_store"
#define VP_KV_CLEAR_FLAG    "vp_clr"

/* JoyInside ACTIVITY 回执码（技术方案 3.5） */
#define VP_CODE_OK              200
#define VP_CODE_NO_LINK         (-1)    /* 本地值：WS 未连接或回执超时，语义同 50001 需重试 */
#define VP_CODE_SPK_NOT_FOUND   40401   /* 声纹不存在：视为已删除 */
#define VP_CODE_NICK_DUP        40901   /* 昵称重复 */
#define VP_CODE_NICK_INVALID    42201   /* 昵称格式非法 */
#define VP_CODE_SERVER_ERR      50001   /* 服务内部错误，可重试 */

typedef enum
{
    VP_OP_NONE = 0,
    VP_OP_UPSERT,       /* 云端注册/补昵称 */
    VP_OP_RENAME,       /* 改昵称 */
    VP_OP_DELETE,       /* 删除单个 */
    VP_OP_CLEAR,        /* 清空全部 */
} vp_op_t;

typedef enum
{
    VP_TARGET_JOY   = 0x01,
    VP_TARGET_XIOT  = 0x02,
    VP_TARGET_MCU   = 0x04,
} vp_target_t;

typedef struct
{
    uint8_t  used;                      /* 0=空槽 */
    char     spk_id[VP_SPK_ID_MAX];     /* 云端主键，'\0' 结尾 */
    char     nick[VP_NICK_MAX];         /* UTF-8，可为空串 */
    uint32_t rev;                       /* 本地修订号，单调递增 */
} vp_slot_t;

typedef struct
{
    uint8_t  version;                   /* 结构版本，当前 1 */
    uint8_t  slot_cnt;                  /* 固定 VP_SLOT_MAX */
    uint16_t reserved;
    uint32_t next_rev;
    vp_slot_t slots[VP_SLOT_MAX];
} vp_db_t;

typedef struct
{
    uint8_t  op;                        /* vp_op_t */
    uint8_t  slot;                      /* 1..5，CLEAR 时为 0 */
    uint8_t  targets;                   /* vp_target_t 位或 */
    uint8_t  retry;
    uint32_t seq;                       /* 入队序号，LWW 合并/丢弃依据 */
    uint32_t base_rev;                  /* 入队时的槽位 rev，判断回滚前是否已被新 LWW 覆盖 */
    char     spk_id[VP_SPK_ID_MAX];
    char     nick[VP_NICK_MAX];         /* 目标昵称 */
    char     old_nick[VP_NICK_MAX];     /* 操作前旧昵称快照 */
} vp_pending_t;

typedef struct
{
    uint8_t  version;
    uint8_t  cnt;
    uint16_t reserved;
    vp_pending_t items[VP_OUTBOX_MAX];
} vp_outbox_t;

typedef struct
{
    uint32_t    magic;                  /* 'VP01' */
    uint16_t    version;
    uint16_t    dirty_piid_mask;        /* 待上报 XIOT 的属性位图：bit0=piid2 … bit9=piid11 */
    uint32_t    next_seq;               /* 下一个入队序号，跨重启单调 */
    vp_db_t     db;
    vp_outbox_t out;
    uint16_t    crc16;                  /* CCITT，覆盖 magic 到 out 的全部字节 */
} vp_store_t;

/* ===== 对外 API：既有文件按施工文档 W2~W12 的挂载点调用 ===== */

/* 加载表并启动 worker，main.c 在 uart_handler() 之后调用 */
int  vp_init(void);

/* joyinside.c 的 e_call_skill() 判定 intentClassify=="声纹注册" 后调用 */
void vp_on_skill_event(cJSON *data_obj);

/* joyinside.c 的 cloud_recv_process() 在判定 code!=200 之前调用，传入完整 root；命中返回 1 */
int  vp_on_activity_reply(cJSON *root_obj);

/* main.c 的 joyinside_cloud_connected() / xiot_cloud_connected() 调用 */
void vp_on_ws_connected(void);
void vp_on_xiot_connected(void);

/* main.c 的 system_reset() 在删除 botid/devicetoken 之前调用 */
void vp_on_factory_reset(void);

/* spec_protocol.c 属性读/写分发调用；读 STRING 内部 strdup，调用方负责释放 */
void vp_xiot_read(int piid, xiot_prop_result_t *result);
void vp_xiot_write(int piid, xiot_prop_val_t *val, xiot_prop_result_t *result);

/* module_spec.c 全量上报 / spec_protocol.c 属性写后的变化上报 */
void vp_xiot_notify_all(void);
void vp_xiot_change(int prop_count, int piids[]);

/* cloud.c 的 _action_out() 拦截 siid=154 的方法调用，只填 result，由调用方统一回 XCP */
void vp_xiot_action(xiot_action_t *act, xiot_action_result_t *res);

/* protocol.c 命令分发表用，签名与 protocol_callback_t 一致 */
void vp_mcu_query(uint8_t *data, uint16_t len, void *user_data);
void vp_mcu_delete(uint8_t *data, uint16_t len, void *user_data);
void vp_mcu_rename(uint8_t *data, uint16_t len, void *user_data);

/* ===== 以下为 voiceprint 目录内 .c 之间的内部接口，目录外不要调用 ===== */

typedef enum
{
    VP_MSG_NONE = 0,            /* 只用来唤醒 worker 立刻跑一轮发件箱 */
    VP_MSG_JOY_UPSERT,          /* WS 收到声纹注册事件 */
    VP_MSG_MCU_DELETE,          /* 串口 0x0421 */
    VP_MSG_MCU_RENAME,          /* 串口 0x0422 */
    VP_MSG_WS_UP,               /* WS 连接建立 */
    VP_MSG_XIOT_UP,             /* XIOT 连接建立 */
    VP_MSG_TABLE_REBUILT,       /* 云端列表回执重建了本地表 */
} vp_msg_type_t;

#define VP_MSG_DATA_MAX     40      /* 串口小包拷贝上限：0x0422 最长 1+1+36 */

typedef struct
{
    uint8_t type;
    uint8_t len;
    char    spk_id[VP_SPK_ID_MAX];
    char    nick[VP_NICK_MAX];
    uint8_t data[VP_MSG_DATA_MAX];
} vp_msg_t;

/* voiceprint_db.c：除 vp_db_init 外，其余都要求调用方已持锁 */
void        vp_lock(void);
void        vp_unlock(void);
vp_store_t *vp_store(void);
int         vp_store_save(void);
int         vp_db_init(void);
int         vp_slot_find_by_spk(const char *spk_id);
int         vp_slot_alloc(void);
void        vp_slot_fill(int slot, const char *spk_id, const char *nick);
void        vp_slot_set_nick(int slot, const char *nick);
void        vp_slot_delete(int slot);
void        vp_table_clear(void);
bool        vp_slot_is_used(int slot);
void        vp_nick_trim(const char *in, char *out, int out_size);
bool        vp_nick_ok(int slot, const char *nick);
uint32_t    vp_alloc_seq(void);
void        vp_dirty_set(uint16_t mask);
void        vp_dirty_clear(uint16_t mask);
uint16_t    vp_dirty_get(void);

/* voiceprint_sync.c */
int         vp_sync_init(void);
bool        vp_resetting(void);
void        vp_set_resetting(bool on);
void        vp_msg_post(const vp_msg_t *msg);
void        vp_wake_worker(void);
int         vp_enqueue(int op, int slot, uint8_t targets, const char *spk_id,
                       const char *nick, const char *old_nick, uint32_t base_rev);
bool        vp_ensure_ws_connected(uint32_t wait_ms);
void        vp_ws_conn_signal(void);
int64_t     vp_now_ms(void);
bool        vp_clear_flag_exists(void);
void        vp_clear_flag_clear(void);
const char *vp_op_name(int op);        /* 日志用：VP_OP_xxx 的可读名 */
const char *vp_code_name(int code);    /* 日志用：云端回执码的中文含义 */

/* voiceprint_joy.c */
int         vp_joy_init(void);
int         vp_send_activity(int op, const char *spk_id, const char *nick);
void        vp_request_spk_list(void);

/* voiceprint_mcu.c */
bool        vp_mcu_notify_delete(const uint8_t *slots, int count);
bool        vp_mcu_notify_update(int slot, const char *nick);
void        vp_mcu_reply_delete(const uint8_t *slots, int count);
void        vp_mcu_reply_rename(uint8_t result);

#ifdef __cplusplus
}
#endif

#endif /* __VOICEPRINT_H__ */
