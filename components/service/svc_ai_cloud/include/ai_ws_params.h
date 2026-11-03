/* AI 对话 WebSocket URL 参数构造器（svc_ai_cloud 内部）。 */

#pragma once

#ifdef __cplusplus
extern "C"
{
#endif

    char *ai_ws_generate_auth_params(const char *access_key_id,
                                     const char *access_key_secret,
                                     const char *botid,
                                     const char *version,
                                     char access_sign[33]);

#ifdef __cplusplus
}
#endif
