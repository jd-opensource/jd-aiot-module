/* Wi-Fi 服务：把 wifi_manager 回调转成事件总线事件。 */

#pragma once

#include "app_service.h"

#ifdef __cplusplus
extern "C"
{
#endif

const app_service_t *svc_wifi_service(void);

#ifdef __cplusplus
}
#endif
