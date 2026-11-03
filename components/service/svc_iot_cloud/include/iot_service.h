/* IoT 控制云服务（xiot / xcp_client）：属性、OTA、定时器和下载。 */

#pragma once

#include <stdbool.h>
#include "app_service.h"

#ifdef __cplusplus
extern "C"
{
#endif

    const app_service_t *iot_service(void);

    esp_err_t iot_service_set_suspended(bool suspended);

    bool iot_service_allows_audio_test(void);

    void iot_service_set_audio_test_guard(bool (*active)(void));

    bool iot_service_audio_test_active(void);

    esp_err_t iot_service_stop_alarm(void);

#ifdef __cplusplus
}
#endif
