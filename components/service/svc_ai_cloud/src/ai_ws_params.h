/* AI 对话 WebSocket URL 参数构造器（svc_ai_cloud 内部）。 */

#pragma once

#ifdef __cplusplus
extern "C"
{
#endif

    /**
     * @brief 构造 WebSocket 鉴权查询字符串（V2 nonce/signature 参数）
     * @param[in] access_key_id 访问密钥标识
     * @param[in] access_key_secret 访问密钥
     * @param[in] botid 机器人标识
     * @param[in] version 鉴权版本，必须为 "V2"
     * @param[out] access_sign 接收签名的 33 字节缓冲区
     * @return 动态分配的查询字符串，由调用方释放；失败返回 NULL
     */
    char *ai_ws_generate_auth_params(const char *access_key_id,
                                     const char *access_key_secret,
                                     const char *botid,
                                     const char *version,
                                     char access_sign[33]);

#ifdef __cplusplus
}
#endif
