/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef _MP3_STREAM_H
#define _MP3_STREAM_H

#define MP3_ACC_BUF_SIZE  (32 * 1024)  /* 累积缓冲区大小，按需调整 */

typedef struct {
    uint8_t buf[MP3_ACC_BUF_SIZE];
    size_t  len;          /* 当前有效数据长度 */
    bool    synced;       /* 是否已建立帧同步 */
    bool    vbr_checked;  /* 是否已检查过 VBR 头 */
    bool    id3_skipped;  /* 是否已完成文件头 ID3 跳过 */
} mp3_stream_t;

typedef struct {
    int  bitrate;        /* kbps */
    int  samplerate;     /* Hz */
    int  padding;        /* 0 or 1 */
    int  frame_length;   /* 帧总长度(字节) */
    int  samples;        /* 每帧采样数 */
    int  version_index;  /* 0=MPEG1, 1=MPEG2/2.5 */
    int  layer_index;    /* 0=LayerI, 1=LayerII, 2=LayerIII */
    int  channel_mode;   /* 0=Stereo,1=JointStereo,2=DualChannel,3=Mono */
    bool is_mpeg1;
} mp3_frame_info_t;


typedef enum {
    VBR_NONE = 0,
    VBR_XING,   /* Xing(VBR) 或 Info(CBR，格式同 Xing) */
    VBR_VBRI,   /* Fraunhofer VBRI */
} mp3_vbr_type_t;

typedef struct {
    mp3_vbr_type_t type;
    uint32_t       total_frames; /* 0 = 未提供 */
    uint32_t       total_bytes;  /* 0 = 未提供 */
} mp3_vbr_info_t;

/* 音频帧回调：每提取到一个可送解码器的音频帧调用一次 */
typedef void (*mp3_frame_cb)(const uint8_t *frame, int frame_len,
                             const mp3_frame_info_t *info, void *user);
/* VBR 元数据回调（可选，传 NULL 忽略） */
typedef void (*mp3_vbr_cb)(const mp3_vbr_info_t *vbr, void *user);

/* 初始化 */
mp3_stream_t *mp3_stream_init();

/* 初始化 */
void mp3_stream_deinit(mp3_stream_t *st);

/* 复位/清除：动态切换数据源（网络流 <-> MP3 文件）时调用。
 * 丢弃缓冲区全部残留数据并复位所有解析状态。
 * 线程环境下须与 mp3_stream_feed 互斥调用。 */
void mp3_stream_reset(mp3_stream_t *st);

/* 喂入新数据并提取完整帧。
 *   st       - 流状态
 *   data,size- 新到达的数据
 *   cb_frame - 音频帧回调
 *   cb_vbr   - VBR 头回调（可 NULL）
 *   user     - 回调用户参数 */
void mp3_stream_feed(mp3_stream_t *st,
                     const uint8_t *data, size_t size,
                     mp3_frame_cb cb_frame,
                     mp3_vbr_cb  cb_vbr,
                     void *user);


#endif /* _MP3_STREAM_H */
