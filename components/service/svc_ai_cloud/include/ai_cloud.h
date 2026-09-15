/*
 * ai_cloud.h — AI 对话云服务（WebSocket）。
 * 提供 HMAC 鉴权、WebSocket 会话状态机（ASR/TTS/打断/有声书）及
 * Opus 上下行；响应 APP_EVT_CLOUD_CONNECT，上报 APP_EVT_AI_CLOUD_*。
 */

#pragma once

#include <stdbool.h>
#include "app_service.h"

#ifdef __cplusplus
extern "C"
{
#endif

    /**
     * @brief 获取用于注册的服务生命周期描述符
     *
     * @return 指向静态描述符的非空指针
     */
    const app_service_t *ai_cloud_service(void);

    /**
     * @brief 暂停或恢复 AI 云链路及依赖唤醒的对话业务。
     * @param[in] suspended true：抑制新连接并收口当前对话、书流和 WebSocket；
     *                       false：解除抑制，并通过云连接事件异步恢复链路。
     * @note 接口幂等；恢复只表示重连请求已成功投递，不表示 WebSocket 已连接。
     * @return ESP_OK 表示状态切换成功，ESP_ERR_TIMEOUT 表示连接任务未及时退出，其他错误码表示链路操作失败。
     */
    esp_err_t ai_cloud_set_suspended(bool suspended);

#ifdef __cplusplus
}
#endif
