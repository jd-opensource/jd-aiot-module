/* BLE 配网服务：广播 JD.IoT.<mac>，收到 Wi-Fi 凭据后写入 Flash。 */

#pragma once

#include <stdbool.h>

#include "app_service.h"

#ifdef __cplusplus
extern "C"
{
#endif

const app_service_t *svc_ble_service(void);

bool svc_ble_is_provisioning(void);

#ifdef __cplusplus
}
#endif
