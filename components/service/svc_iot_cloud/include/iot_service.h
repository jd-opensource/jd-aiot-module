/*
 * iot_service.h — IoT 控制云服务（xiot / xcp_client）。
 * 管理物模型属性与事件、OTA、定时器和下载，响应
 * APP_EVT_CLOUD_CONNECT 并上报 APP_EVT_IOT_CLOUD_*。
 */

#pragma once

#include "app_service.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 获取用于注册的服务生命周期描述符。
 * @return 指向静态描述符的非空指针
 */
const app_service_t *iot_service(void);

#ifdef __cplusplus
}
#endif
