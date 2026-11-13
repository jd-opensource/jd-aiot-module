/* MP3 头解析的码率与采样率表：有声书与提示音共用同一份数据。 */

#pragma once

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
