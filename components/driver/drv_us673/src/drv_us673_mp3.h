/* MP3 帧头解析与码率/采样率表：有声书与提示音共用同一份实现。 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

/* MP3 帧头解析结果。 */
typedef struct
{
    int version;     /* MPEG 版本编码：3=MPEG-1，2=MPEG-2，0=MPEG-2.5。 */
    int layer;       /* 层编码：1 表示 Layer III。 */
    int kbps;        /* 码率，单位 kbps。 */
    int hz;          /* 采样率，单位 Hz。 */
    int frame_bytes; /* 整帧字节数，含填充位。 */
} us673_mp3_frame_t;

/**
 * @brief 解析四字节 MP3 帧头并算出帧长
 * @param[in] h 指向帧头起始的四字节
 * @param[out] out 解析结果
 * @return 帧头合法且参数可查时返回 true；否则返回 false
 */
bool us673_mp3_parse(const uint8_t h[4], us673_mp3_frame_t *out);

/* MPEG-1 Layer III 码率表，单位 kbps，下标为码率索引。 */
extern const int k_us673_mp3_kbps_mpeg1[16];
/* MPEG-2/2.5 Layer III 码率表，单位 kbps，下标为码率索引。 */
extern const int k_us673_mp3_kbps_mpeg2[16];
/* MPEG-1 采样率表，单位 Hz，下标为采样率索引。 */
extern const int k_us673_mp3_hz_mpeg1[4];
/* MPEG-2 采样率表，单位 Hz，下标为采样率索引。 */
extern const int k_us673_mp3_hz_mpeg2[4];
/* MPEG-2.5 采样率表，单位 Hz，下标为采样率索引。 */
extern const int k_us673_mp3_hz_mpeg25[4];
