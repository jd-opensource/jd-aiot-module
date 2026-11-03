/* 音频服务：管理 US673 驱动与提示音播放。 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "app_service.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* 音量曲线参数最多 11 个，对应自定义曲线在音量 1、10...100 处的采样点。 */
#define SVC_AUDIO_VOLUME_CURVE_PARAM_MAX              11

/* 音量曲线类型取值，与 0x0204 协议中的 Speaker 输出曲线类型一致。 */
#define SVC_AUDIO_VOLUME_CURVE_TYPE_DEFAULT           0 /* 使用 US673 默认音量表 */
#define SVC_AUDIO_VOLUME_CURVE_TYPE_LOG               1 /* 对数曲线 */
#define SVC_AUDIO_VOLUME_CURVE_TYPE_CUSTOM            2 /* 自定义 11 点曲线 */

/* 灵敏度偏移允许范围，单位 0.1，-100～100 即 -10.0～+10.0，与 US673 原厂灵敏度调节范围一致。 */
#define SVC_AUDIO_KWS_SENSITIVITY_MIN                 (-100)
#define SVC_AUDIO_KWS_SENSITIVITY_MAX                 (100)

/**
 * @brief 扬声器音量曲线：type 决定 params 的含义和有效个数。
 */
typedef struct
{
    uint8_t type;                                     /* 曲线类型：默认表、对数或自定义 */
    uint8_t reserved[3];                              /* 对齐保留，写入 0 */
    int32_t params[SVC_AUDIO_VOLUME_CURVE_PARAM_MAX]; /* 对数型 max/min/k；自定义型 11 点；单位 dB×100 */
} svc_audio_volume_curve_t;

esp_err_t svc_audio_set_volume(int requested_volume, int *applied_volume);

int svc_audio_get_volume(void);

esp_err_t svc_audio_set_enabled(bool enabled);

bool svc_audio_is_enabled(void);

esp_err_t svc_audio_set_speaker_muted(bool muted);

bool svc_audio_is_speaker_muted(void);

esp_err_t svc_audio_set_mic_muted(bool muted);

bool svc_audio_is_mic_muted(void);

esp_err_t svc_audio_set_full_duplex(bool enabled);

bool svc_audio_is_full_duplex(void);

esp_err_t svc_audio_set_volume_curve(const svc_audio_volume_curve_t *curve);

esp_err_t svc_audio_set_kws_sensitivity(int8_t wakeup_offset_01, int8_t cmd_offset_01);

const app_service_t *svc_audio_service(void);

#ifdef __cplusplus
}
#endif
