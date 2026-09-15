/*
 * svc_audio.h — 音频服务，负责管理 US673 驱动与提示音播放。
 * 将 US673 接入事件总线：唤醒上报转换为 APP_EVT_WAKEUP，并处理提示音播放。
 */

#pragma once

#include "app_service.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

/**
 * @brief 统一限制、持久化并发布设备音量。
 * @param requested_volume 请求设置的原始音量。
 * @param applied_volume 非空时接收限制到 10～100 后的最终音量。
 * @return 成功、服务未初始化、存储错误或事件投递错误。
 */
esp_err_t svc_audio_set_volume(int requested_volume, int *applied_volume);

/**
 * @brief 获取用于注册的音频服务生命周期描述符。
 *
 * @return 指向静态描述符的非空指针。
 */
const app_service_t *svc_audio_service(void);

#ifdef __cplusplus
}
#endif
