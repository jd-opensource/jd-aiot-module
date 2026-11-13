/* MP3 帧头解析与码率/采样率表，供 drv_us673_book.c 与 drv_us673_prompt.c 共用。 */

#include "drv_us673_mp3.h"

/* MPEG-1 Layer III 码率表，单位 kbps，下标为码率索引。 */
const int k_us673_mp3_kbps_mpeg1[16] =
{
    0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0
};

/* MPEG-2/2.5 Layer III 码率表，单位 kbps，下标为码率索引。 */
const int k_us673_mp3_kbps_mpeg2[16] =
{
    0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0
};

/* MPEG-1 采样率表，单位 Hz，下标为采样率索引。 */
const int k_us673_mp3_hz_mpeg1[4] =
{
    44100, 48000, 32000, 0
};

/* MPEG-2 采样率表，单位 Hz，下标为采样率索引。 */
const int k_us673_mp3_hz_mpeg2[4] =
{
    22050, 24000, 16000, 0
};

/* MPEG-2.5 采样率表，单位 Hz，下标为采样率索引。 */
const int k_us673_mp3_hz_mpeg25[4] =
{
    11025, 12000, 8000, 0
};

/* 判断四字节帧头前两位是不是 MP3 同步字。 */
static bool us673_mp3_is_sync(const uint8_t *h)
{
    return h[0] == 0xFF && (h[1] & 0xE0) == 0xE0;
}

bool us673_mp3_parse(const uint8_t h[4], us673_mp3_frame_t *out)
{
    /* 指针为空时没有可解析的帧头。 */
    if (!h || !out || !us673_mp3_is_sync(h))
    {
        return false;
    }

    int version = (h[1] >> 3) & 3; /* MPEG 版本编码 */
    int layer = (h[1] >> 1) & 3;   /* MPEG 层编码 */
    int bri = (h[2] >> 4) & 0xF;   /* 码率索引 */
    int sri = (h[2] >> 2) & 3;     /* 采样率索引 */
    int pad = (h[2] >> 1) & 1;     /* 帧填充位 */

    /* 版本保留值、非 Layer III、码率空闲/非法、采样率保留值都算无效帧头。 */
    if (version == 1 || layer != 1 || bri == 0 || bri == 15 || sri == 3)
    {
        return false;
    }

    int kbps = (version == 3 ? k_us673_mp3_kbps_mpeg1 : k_us673_mp3_kbps_mpeg2)[bri];
    int hz = version == 3 ? k_us673_mp3_hz_mpeg1[sri]
                          : (version == 2 ? k_us673_mp3_hz_mpeg2[sri] : k_us673_mp3_hz_mpeg25[sri]);

    /* 码率或采样率查不到时算不出帧长。 */
    if (kbps == 0 || hz == 0)
    {
        return false;
    }

    out->version = version;
    out->layer = layer;
    out->kbps = kbps;
    out->hz = hz;
    out->frame_bytes = (version == 3 ? 144 : 72) * (kbps * 1000) / hz + pad;
    return true;
}
