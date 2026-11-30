/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

/* ============================================================================
 * mp3_stream.c  --  流式 MP3 audio frame 提取器（单文件版，可直接复制使用）
 * ----------------------------------------------------------------------------
 * 功能：
 *   1. 从任意分片的网络/文件数据流中，切分出完整的 MP3 audio frame；
 *   2. 自动跳过文件头部 ID3v2 标签；
 *   3. 自动识别并跳过 Xing/Info/VBRI 等 VBR 头（不当作音频帧送解码器）；
 *   4. 双帧同步校验，排除伪同步字，保证帧边界正确；
 *   5. 提供 reset 接口，支持动态切换数据源（网络流 <-> MP3 文件）。
 *
 * 使用方式（三步）：
 *   mp3_stream_t st;
 *   mp3_stream_init(&st);
 *   // 每收到一片数据就调用：
 *   mp3_stream_feed(&st, data, size, on_audio_frame, on_vbr_header, user);
 *   // 切换数据源时：
 *   mp3_stream_reset(&st);
 *
 * 编译：
 *   gcc -o mp3_stream mp3_stream.c -Wall -O2
 *   ./mp3_stream test.mp3        （示例 main 从命令行读取文件，默认 test.mp3）
 *
 * 若仅作为模块使用，编译时定义 MP3_STREAM_NO_MAIN 去掉示例 main：
 *   gcc -c mp3_stream.c -DMP3_STREAM_NO_MAIN -Wall -O2
 * ==========================================================================*/

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"

#include "mp3_stream.h"

#include "audio.h"

#include "joyinside_log.h"

/* ============================================================================
 * 一、MP3 帧头解析
 * ==========================================================================*/

/* 比特率表 [version_index][layer_index][bitrate_index]  单位: kbps
 *   version_index: 0=MPEG1, 1=MPEG2/2.5
 *   layer_index:   0=LayerI, 1=LayerII, 2=LayerIII */
static const int mp3_bitrate_table[2][3][16] = {
    { /* MPEG1 */
        {0,32,64,96,128,160,192,224,256,288,320,352,384,416,448,-1}, /* Layer I   */
        {0,32,48,56, 64, 80, 96,112,128,160,192,224,256,320,384,-1}, /* Layer II  */
        {0,32,40,48, 56, 64, 80, 96,112,128,160,192,224,256,320,-1}, /* Layer III */
    },
    { /* MPEG2 / MPEG2.5 */
        {0,32,48,56,64,80,96,112,128,144,160,176,192,224,256,-1},    /* Layer I   */
        {0, 8,16,24,32,40,48, 56, 64, 80, 96,112,128,144,160,-1},    /* Layer II  */
        {0, 8,16,24,32,40,48, 56, 64, 80, 96,112,128,144,160,-1},    /* Layer III */
    }
};

/* 采样率表 [version][index]  单位: Hz
 *   version: 0=MPEG1, 1=MPEG2, 2=MPEG2.5 */
static const int mp3_samplerate_table[3][4] = {
    {44100, 48000, 32000, -1}, /* MPEG1   */
    {22050, 24000, 16000, -1}, /* MPEG2   */
    {11025, 12000,  8000, -1}, /* MPEG2.5 */
};

/* 每帧采样数 [version_index][layer_index] */
static const int mp3_samples_per_frame[2][3] = {
    {384, 1152, 1152}, /* MPEG1     : Layer I, II, III */
    {384, 1152,  576}, /* MPEG2/2.5 : Layer I, II, III */
};

/* 解析 4 字节帧头。成功返回帧长(>0)，失败返回 0 */
static int mp3_parse_header(const uint8_t *p, mp3_frame_info_t *info)
{
    /* 同步字：前 11 位必须全为 1 */
    if (p[0] != 0xFF || (p[1] & 0xE0) != 0xE0)
        return 0;

    int version_bits = (p[1] >> 3) & 0x03; /* 00=2.5, 01=保留, 10=2, 11=1 */
    int layer_bits   = (p[1] >> 1) & 0x03; /* 00=保留, 01=III, 10=II, 11=I */
    int bitrate_idx  = (p[2] >> 4) & 0x0F;
    int samprate_idx = (p[2] >> 2) & 0x03;
    int padding      = (p[2] >> 1) & 0x01;
    int channel_mode = (p[3] >> 6) & 0x03;

    /* 校验保留/无效值 */
    if (version_bits == 0x01) return 0;
    if (layer_bits   == 0x00) return 0;
    if (bitrate_idx  == 0x00 || bitrate_idx == 0x0F) return 0; /* 自由格式/无效 */
    if (samprate_idx == 0x03) return 0;

    int version_index, samplerate_ver;
    switch (version_bits) {
        case 0x03: version_index = 0; samplerate_ver = 0; break; /* MPEG1   */
        case 0x02: version_index = 1; samplerate_ver = 1; break; /* MPEG2   */
        case 0x00: version_index = 1; samplerate_ver = 2; break; /* MPEG2.5 */
        default:   return 0;
    }

    int layer_index;
    switch (layer_bits) {
        case 0x03: layer_index = 0; break; /* Layer I   */
        case 0x02: layer_index = 1; break; /* Layer II  */
        case 0x01: layer_index = 2; break; /* Layer III */
        default:   return 0;
    }

    int bitrate    = mp3_bitrate_table[version_index][layer_index][bitrate_idx];
    int samplerate = mp3_samplerate_table[samplerate_ver][samprate_idx];
    if (bitrate <= 0 || samplerate <= 0)
        return 0;

    int spf = mp3_samples_per_frame[version_index][layer_index];
    int frame_length;
    if (layer_index == 0) /* Layer I */
        frame_length = ((12 * bitrate * 1000 / samplerate) + padding) * 4;
    else                  /* Layer II / III */
        frame_length = (spf / 8) * bitrate * 1000 / samplerate + padding;

    if (frame_length <= 4)
        return 0;

    if (info) {
        info->bitrate       = bitrate;
        info->samplerate    = samplerate;
        info->padding       = padding;
        info->frame_length  = frame_length;
        info->samples       = spf;
        info->version_index = version_index;
        info->layer_index   = layer_index;
        info->channel_mode  = channel_mode;
        info->is_mpeg1      = (version_bits == 0x03);
    }
    return frame_length;
}

/* ============================================================================
 * 二、ID3 标签处理
 * ==========================================================================*/

/* 解析 synchsafe integer（ID3v2 使用，每字节仅低 7 位有效） */
static uint32_t mp3_decode_synchsafe(const uint8_t *p)
{
    return ((uint32_t)(p[0] & 0x7F) << 21) |
           ((uint32_t)(p[1] & 0x7F) << 14) |
           ((uint32_t)(p[2] & 0x7F) <<  7) |
           ((uint32_t)(p[3] & 0x7F));
}

/* 检查缓冲区头部是否为 ID3v2 标签。
 * 是则返回标签总长度（含 10 字节头，含可能的 footer）；否则返回 0。
 * 需要至少 10 字节。 */
static size_t mp3_detect_id3v2(const uint8_t *buf, size_t len)
{
    if (len < 10) return 0;
    if (buf[0] != 'I' || buf[1] != 'D' || buf[2] != '3') return 0;
    if (buf[3] == 0xFF || buf[4] == 0xFF) return 0; /* 无效版本 */

    uint32_t tag_size = mp3_decode_synchsafe(buf + 6);
    size_t total = (size_t)tag_size + 10;

    /* ID3v2.4 footer（flags bit4） */
    if (buf[5] & 0x10)
        total += 10;

    return total;
}

/* 检查是否为 ID3v1 标签（128 字节，尾部标记 "TAG"）。
 * 供随机访问文件场景使用；流式场景一般无需调用。
 * 加 unused 属性避免仅作模块使用时的 -Wunused 告警。 */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((unused))
#endif
static bool mp3_detect_id3v1(const uint8_t *buf, size_t len)
{
    return len >= 128 && buf[0] == 'T' && buf[1] == 'A' && buf[2] == 'G';
}

/* ============================================================================
 * 三、Xing / Info / VBRI VBR 头识别
 * ==========================================================================*/

/* Xing/Info 头在首帧数据区内的偏移：取决于版本与声道模式 */
static int mp3_xing_offset(const mp3_frame_info_t *info)
{
    if (info->is_mpeg1)
        return (info->channel_mode == 3) ? 21 : 36; /* 3 = mono */
    else
        return (info->channel_mode == 3) ? 13 : 21;
}

/* 检查帧内是否含 Xing/Info/VBRI 头。frame 指向完整帧（含帧头） */
static bool mp3_detect_vbr_header(const uint8_t *frame, int frame_len,
                                  const mp3_frame_info_t *info,
                                  mp3_vbr_info_t *vbr)
{
    vbr->type         = VBR_NONE;
    vbr->total_frames = 0;
    vbr->total_bytes  = 0;

    /* --- Xing / Info --- */
    int xoff = mp3_xing_offset(info);
    if (xoff + 4 <= frame_len) {
        const uint8_t *p = frame + xoff;
        if (memcmp(p, "Xing", 4) == 0 || memcmp(p, "Info", 4) == 0) {
            vbr->type = VBR_XING;
            if (xoff + 8 <= frame_len) {
                uint32_t flags = ((uint32_t)p[4] << 24) | ((uint32_t)p[5] << 16) |
                                 ((uint32_t)p[6] <<  8) |  (uint32_t)p[7];
                int off = xoff + 8;
                if ((flags & 0x01) && off + 4 <= frame_len) { /* total frames */
                    vbr->total_frames = ((uint32_t)frame[off]   << 24) |
                                        ((uint32_t)frame[off+1] << 16) |
                                        ((uint32_t)frame[off+2] <<  8) |
                                         (uint32_t)frame[off+3];
                    off += 4;
                }
                if ((flags & 0x02) && off + 4 <= frame_len) { /* total bytes */
                    vbr->total_bytes  = ((uint32_t)frame[off]   << 24) |
                                        ((uint32_t)frame[off+1] << 16) |
                                        ((uint32_t)frame[off+2] <<  8) |
                                         (uint32_t)frame[off+3];
                }
            }
            return true;
        }
    }

    /* --- VBRI（Fraunhofer），固定偏移 36 字节 --- */
    if (36 + 4 <= frame_len && memcmp(frame + 36, "VBRI", 4) == 0) {
        vbr->type = VBR_VBRI;
        if (36 + 18 <= frame_len) {
            const uint8_t *v = frame + 36;
            /* VBRI: +10 total bytes(4), +14 total frames(4) */
            vbr->total_bytes  = ((uint32_t)v[10] << 24) | ((uint32_t)v[11] << 16) |
                                ((uint32_t)v[12] <<  8) |  (uint32_t)v[13];
            vbr->total_frames = ((uint32_t)v[14] << 24) | ((uint32_t)v[15] << 16) |
                                ((uint32_t)v[16] <<  8) |  (uint32_t)v[17];
        }
        return true;
    }

    return false;
}

/* ============================================================================
 * 四、流式帧提取器
 * ==========================================================================*/

/* 音频帧回调：每提取到一个可送解码器的音频帧调用一次 */
typedef void (*mp3_frame_cb)(const uint8_t *frame, int frame_len,
                             const mp3_frame_info_t *info, void *user);
/* VBR 元数据回调（可选，传 NULL 忽略） */
typedef void (*mp3_vbr_cb)(const mp3_vbr_info_t *vbr, void *user);

/* 初始化 */
mp3_stream_t* mp3_stream_init()
{
    mp3_stream_t *st = (mp3_stream_t *)heap_caps_malloc(sizeof(mp3_stream_t), MALLOC_CAP_SPIRAM);
    if (!st) {
        joyinside_log_err("OOM at alloc mp3_stream_t");
        return NULL;
    }
    st->len         = 0;
    st->synced      = false;
    st->vbr_checked = false;
    st->id3_skipped = false;

    return st;
}

void mp3_stream_deinit(mp3_stream_t *st)
{
    if (!st) {
        return;
    }
    mp3_stream_reset(st);
    free(st);
}

/* 复位/清除：动态切换数据源（网络流 <-> MP3 文件）时调用。
 * 丢弃缓冲区全部残留数据并复位所有解析状态。
 * 线程环境下须与 mp3_stream_feed 互斥调用。 */
void mp3_stream_reset(mp3_stream_t *st)
{
    if (!st) return;
    st->len         = 0;      /* 丢弃全部累积数据       */
    st->synced      = false;  /* 复位帧同步状态         */
    st->vbr_checked = false;  /* 允许对新流重新检测 VBR */
    st->id3_skipped = false;  /* 允许对新流重新跳过 ID3 */
    /* 如需安全清零内容：memset(st->buf, 0, sizeof(st->buf)); */
}

/* 从 start 开始寻找同步字，返回偏移；未找到返回 len。
 * 若末字节为 0xFF 则保留它（可能是跨包同步字前半部分）。 */
static size_t mp3_find_sync(const uint8_t *buf, size_t len, size_t start)
{
    for (size_t i = start; i + 1 < len; i++) {
        if (buf[i] == 0xFF && (buf[i + 1] & 0xE0) == 0xE0)
            return i;
    }
    if (len > 0 && buf[len - 1] == 0xFF)
        return len - 1;
    return len;
}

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
                     void *user)
{
    if (!st || !data || size == 0) return;

    /* 1. 追加数据到累积缓冲区（含溢出保护） */
    if (st->len + size > MP3_ACC_BUF_SIZE) {
        size_t drop = st->len + size - MP3_ACC_BUF_SIZE;
        if (drop >= st->len) {
            st->len = 0;
        } else {
            memmove(st->buf, st->buf + drop, st->len - drop);
            st->len -= drop;
        }
        st->synced = false;
    }
    if (size > MP3_ACC_BUF_SIZE) {
        data += (size - MP3_ACC_BUF_SIZE);
        size  = MP3_ACC_BUF_SIZE;
    }
    memcpy(st->buf + st->len, data, size);
    st->len += size;

    /* 2. 跳过文件头 ID3v2（可能分多包到达） */
    if (!st->id3_skipped) {
        if (st->len < 10) return;              /* 等待至少 10 字节 */
        size_t id3_len = mp3_detect_id3v2(st->buf, st->len);
        if (id3_len > 0) {
            if (st->len < id3_len) return;     /* 标签未收完，继续等 */
            memmove(st->buf, st->buf + id3_len, st->len - id3_len);
            st->len -= id3_len;
        }
        st->id3_skipped = true;
    }

    /* 3. 循环提取完整帧 */
    size_t pos = 0;
    while (1) {
        size_t sync = mp3_find_sync(st->buf, st->len, pos);
        if (sync >= st->len) { pos = sync; break; }
        if (sync + 4 > st->len) { pos = sync; break; }

        mp3_frame_info_t info;
        int frame_len = mp3_parse_header(st->buf + sync, &info);
        if (frame_len == 0) { pos = sync + 1; continue; } /* 伪同步，跳 1 字节 */

        if (sync + (size_t)frame_len > st->len) { pos = sync; break; } /* 帧不完整 */

        /* 双帧同步校验，排除伪同步 */
        size_t next = sync + frame_len;
        if (next + 2 <= st->len) {
            if (!(st->buf[next] == 0xFF && (st->buf[next + 1] & 0xE0) == 0xE0)) {
                pos = sync + 1;
                continue;
            }
        } else {
            /* 下一帧头未到，无法校验：保守等待更多数据 */
            pos = sync;
            break;
        }

        st->synced = true;

        /* 4. 首个有效帧检查 VBR 头（只检查一次） */
        if (!st->vbr_checked) {
            st->vbr_checked = true;
            mp3_vbr_info_t vbr;
            if (mp3_detect_vbr_header(st->buf + sync, frame_len, &info, &vbr)) {
                if (cb_vbr) cb_vbr(&vbr, user); /* VBR 帧不含音频，跳过 */
                pos = next;
                continue;
            }
        }

        /* 5. 输出音频帧 */
        if (cb_frame) cb_frame(st->buf + sync, frame_len, &info, user);
        pos = next;
    }

    /* 6. 搬移剩余未处理数据到缓冲区头部 */
    if (pos > 0) {
        if (pos < st->len) {
            memmove(st->buf, st->buf + pos, st->len - pos);
            st->len -= pos;
        } else {
            st->len = 0;
        }
    }
}

/* ============================================================================
 * 五、示例 main（定义 MP3_STREAM_NO_MAIN 可去掉）
 * ==========================================================================*/
#ifndef MP3_STREAM_NO_MAIN

typedef struct {
    int frame_count;
    int bitrate;
    int samplerate;
} player_ctx_t;

static void on_audio_frame(const uint8_t *frame, int frame_len,
                           const mp3_frame_info_t *info, void *user)
{
    player_ctx_t *ctx = (player_ctx_t *)user;
    ctx->frame_count++;
    ctx->bitrate    = info->bitrate;
    ctx->samplerate = info->samplerate;

    if (ctx->frame_count <= 10 || (ctx->frame_count % 100) == 0) {
        printf("[Frame %4d] len=%4d  %dkbps  %dHz  %s\n",
               ctx->frame_count, frame_len,
               info->bitrate, info->samplerate,
               info->channel_mode == 3 ? "Mono" : "Stereo");
    }

    /* 送给解码器/播放器：
     *   mp3_decoder_decode(frame, frame_len, pcm_out, &pcm_len);
     *   player_write(pcm_out, pcm_len); */
    (void)frame;
}

static void on_vbr_header(const mp3_vbr_info_t *vbr, void *user)
{
    (void)user;
    const char *type = (vbr->type == VBR_XING) ? "Xing/Info" : "VBRI";
    printf("[VBR Header: %s] total_frames=%u  total_bytes=%u\n",
           type, vbr->total_frames, vbr->total_bytes);
}

int main(int argc, char **argv)
{
    const char *path = (argc > 1) ? argv[1] : "test.mp3";

    FILE *fp = fopen(path, "rb");
    if (!fp) { fprintf(stderr, "无法打开文件: %s\n", path); return 1; }

    mp3_stream_t stream;
    mp3_stream_init(&stream);

    player_ctx_t ctx = {0, 0, 0};

    uint8_t recv_buf[1500]; /* 模拟网络 MTU 大小的分片 */
    size_t  n;
    while ((n = fread(recv_buf, 1, sizeof(recv_buf), fp)) > 0) {
        mp3_stream_feed(&stream, recv_buf, n,
                        on_audio_frame, on_vbr_header, &ctx);
    }
    fclose(fp);

    printf("\n总共提取 %d 个音频帧  %dkbps  %dHz\n",
           ctx.frame_count, ctx.bitrate, ctx.samplerate);

    /* 演示动态切换数据源：切换前复位 */
    mp3_stream_reset(&stream);
    /* 之后即可用同一个 stream 接收新数据源 ... */

    return 0;
}

#endif /* MP3_STREAM_NO_MAIN */
