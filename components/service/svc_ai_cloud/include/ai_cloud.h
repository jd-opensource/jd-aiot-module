/*
 * ai_cloud.h — AI 对话云服务（WebSocket）。
 * 提供 HMAC 鉴权、WebSocket 会话状态机（ASR/TTS/打断/有声书）及
 * Opus 上下行；响应 APP_EVT_CLOUD_CONNECT，上报 APP_EVT_AI_CLOUD_*。
 */

#pragma once

#include "app_service.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 获取用于注册的服务生命周期描述符
 *
 * @return 指向静态描述符的非空指针
 */
const app_service_t *ai_cloud_service(void);

#ifdef __cplusplus
}
#endif
