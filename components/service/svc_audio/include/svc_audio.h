/*
 * svc_audio.h — 音频服务，负责管理 US673 驱动与提示音播放。
 * 将 US673 接入事件总线：唤醒上报转换为 APP_EVT_WAKEUP，并处理提示音播放。
 */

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

/**
 * @brief 限制设备音量、写入 Flash 并发布变更。
 * @param requested_volume 请求设置的原始音量。
 * @param applied_volume 非空时接收限制到 10～100 后的最终音量。
 * @return 成功、服务未初始化、存储错误或事件投递错误。
 */
esp_err_t svc_audio_set_volume(int requested_volume, int *applied_volume);

/**
 * @brief 读取音频服务保存的目标音量。
 * @return 10～100之间的目标音量。
 */
int svc_audio_get_volume(void);

/**
 * @brief 设置音频总使能；关闭时MIC与扬声器均不可用，开启时恢复各自独立偏好。
 * @param[in] enabled true表示总使能开启，false表示全部禁用。
 * @return ESP_OK表示硬件应用与 Flash 写入均成功；其他值表示设置失败。
 */
esp_err_t svc_audio_set_enabled(bool enabled);

/**
 * @brief 查询音频总使能目标状态。
 * @return true表示总使能开启，false表示关闭。
 */
bool svc_audio_is_enabled(void);

/**
 * @brief 设置扬声器独立静音偏好。
 * @param[in] muted true表示静音，false表示解除静音。
 * @return ESP_OK表示US673确认并完成写入 Flash；其他值表示失败。
 */
esp_err_t svc_audio_set_speaker_muted(bool muted);

/**
 * @brief 查询扬声器独立静音偏好。
 * @return true表示静音，false表示未静音。
 */
bool svc_audio_is_speaker_muted(void);

/**
 * @brief 设置MIC独立静音偏好。
 * @param[in] muted true表示静音，false表示解除静音。
 * @return ESP_OK表示状态已应用并写入 Flash；其他值表示失败。
 */
esp_err_t svc_audio_set_mic_muted(bool muted);

/**
 * @brief 查询MIC独立静音偏好。
 * @return true表示静音，false表示未静音。
 */
bool svc_audio_is_mic_muted(void);

/**
 * @brief 设置全双工对话模式并写入 Flash。
 * @param[in] enabled true表示全双工多轮，false表示单轮。
 * @return ESP_OK表示成功；其他值表示写入 Flash 失败。
 */
esp_err_t svc_audio_set_full_duplex(bool enabled);

/**
 * @brief 查询全双工对话模式。
 * @return true表示全双工多轮，false表示单轮。
 */
bool svc_audio_is_full_duplex(void);

/**
 * @brief 设置扬声器音量曲线，写入 Flash 后下发 US673。
 * @param[in] curve 曲线类型与参数；type 为默认表时清除 Flash 中保存的曲线并恢复 US673 默认音量表。
 * @return ESP_OK 表示已下发并写入 Flash；其他值表示参数、服务状态、Flash 或硬件错误。
 */
esp_err_t svc_audio_set_volume_curve(const svc_audio_volume_curve_t *curve);

/**
 * @brief 分别设置唤醒词与命令词的灵敏度偏移，写入 Flash 后下发 US673。
 *
 * @param[in] wakeup_offset_01 唤醒词灵敏度偏移，单位 0.1，取值 -100～100 即 -10.0～+10.0；
 *                             US673 唤醒词默认阈值为 -4，实际阈值 = -4 + 偏移/10.0。
 * @param[in] cmd_offset_01 命令词灵敏度偏移，单位 0.1，取值 -100～100 即 -10.0～+10.0；
 *                          US673 命令词默认阈值为 -4，实际阈值 = -4 + 偏移/10.0。
 * @return ESP_OK 表示已下发并写入 Flash；其他值表示参数、服务状态、Flash 或硬件错误。
 */
esp_err_t svc_audio_set_kws_sensitivity(int8_t wakeup_offset_01, int8_t cmd_offset_01);

/**
 * @brief 获取用于注册的音频服务描述符。
 *
 * @return 指向静态描述符的非空指针。
 */
const app_service_t *svc_audio_service(void);

#ifdef __cplusplus
}
#endif
