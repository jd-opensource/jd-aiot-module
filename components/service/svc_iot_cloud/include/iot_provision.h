/* xiot 设备证书激活接口。 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

esp_err_t iot_provision_ensure_cert(void);

#ifdef __cplusplus
}
#endif
