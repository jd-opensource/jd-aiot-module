/* MP3 头解析的码率与采样率表，供 drv_us673_book.c 与 drv_us673_prompt.c 共用。 */

#include "drv_us673_mp3_tables.h"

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
