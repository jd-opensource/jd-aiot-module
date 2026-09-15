/*
 * svc_audio.h — 音频服务，负责管理 US673 驱动与提示音播放。
 * 将 US673 接入事件总线：唤醒上报转换为 APP_EVT_WAKEUP，并处理提示音播放。
 */

#pragma once

#include "app_service.h"

#ifdef __cplusplus
extern "C"
{
#endif

/**
 * @brief 获取用于注册的音频服务生命周期描述符。
 *
 * @return 指向静态描述符的非空指针。
 */
const app_service_t *svc_audio_service(void);

#ifdef __cplusplus
}
#endif
