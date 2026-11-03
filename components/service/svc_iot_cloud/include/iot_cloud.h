/* xiot 控制链路：读取证书与 URL，构造连接后交给 xcp_client 重连。 */

#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

    esp_err_t iot_cloud_start(void);

    void iot_cloud_stop(void);

    bool iot_cloud_is_started(void);

    void *iot_cloud_get_client(void);

    bool iot_cloud_is_connected(void);

    void iot_cloud_set_connected(bool connected);

#ifdef __cplusplus
}
#endif
