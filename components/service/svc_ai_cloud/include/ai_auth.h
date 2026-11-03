/* AI 云端鉴权：签名、getToken、注册配置 botid 并写入 Flash。 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

    esp_err_t ai_auth_ensure_botid(void);

#ifdef __cplusplus
}
#endif
