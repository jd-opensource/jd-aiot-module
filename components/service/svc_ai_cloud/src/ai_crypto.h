/*
 * AI 云端签名辅助：提供 HMAC-MD5 请求签名和 MD5 十六进制摘要，
 * 供 ai_auth 与 ai_ws_params 共用。
 */

#pragma once

#ifdef __cplusplus
extern "C"
{
#endif

    /**
     * @brief 规范化并排序云端 V2 参数，然后生成 HMAC-MD5 十六进制签名。
     * @param[in] access_key_id 参与签名的访问密钥标识，不得为 NULL。
     * @param[in] access_key_secret 执行 HMAC 的访问密钥，不得为 NULL。
     * @param[in] access_nonce 参与签名的随机 nonce，不得为 NULL。
     * @param[in] access_timestamp 参与签名的毫秒时间戳字符串，不得为 NULL。
     * @param[in] bot_id 可选的机器人标识；为 NULL 时不加入签名字段。
     * @param[out] hexdigest 接收 32 个十六进制字符及末尾 NUL 的 33 字节缓冲区。
     * @return 成功返回 0；必需参数为空返回 -1；内存分配失败返回 -2；
     *         mbedTLS 初始化、开始、更新或结束 HMAC 失败依次返回 -3、-4、-5、-6。
     */
    int ai_crypto_signature(char *access_key_id,
                            char *access_key_secret,
                            char *access_nonce,
                            char *access_timestamp,
                            char *bot_id,
                            char hexdigest[33]);

    /**
     * @brief 计算输入缓冲区的 MD5，并输出 32 位小写十六进制摘要。
     * @param[in] data 参与摘要计算的输入字节起始地址。
     * @param[in] len 参与摘要计算的输入字节数。
     * @param[out] hash 接收 32 个十六进制字符及末尾 NUL 的 33 字节缓冲区。
     * @return 固定返回 0，表示摘要处理流程已经完成。
     */
    int ai_crypto_md5_hex(const char *data, int len, char hash[33]);

#ifdef __cplusplus
}
#endif
