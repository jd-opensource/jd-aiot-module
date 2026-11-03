/* xiot 物模型属性上报。 */

#pragma once

#include "esp_err.h"
#include "xiot_protocol.h"

#ifdef __cplusplus
extern "C"
{
#endif

    esp_err_t iot_property_notify_batch(void *client,
                                        xiot_prop_info_t *infos,
                                        xiot_prop_val_t *vals,
                                        int prop_count);

    void iot_property_module_notify(void *client);

#ifdef __cplusplus
}
#endif
