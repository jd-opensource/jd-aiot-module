/* xiot 物模型与 AT 控制面的桥接接口。 */

#pragma once

#include <stdint.h>

#include "xcp_client.h"

#ifdef __cplusplus
extern "C"
{
#endif

    void iot_spec_init(void);

    void iot_spec_prop_read(const char *id, xiot_query_read_prop_params_t *params);

    void iot_spec_prop_write(const char *id, xiot_query_write_prop_params_t *params);

    void iot_spec_invoke_action(const char *id, xiot_query_action_params_t *params);

    void iot_spec_arm_notify_all(int32_t timeout_sec);

#ifdef __cplusplus
}
#endif
