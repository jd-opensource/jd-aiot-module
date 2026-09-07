/*
 * AI 云端签名辅助：提供 HMAC-MD5 请求签名和 MD5 十六进制摘要，
 * 供 ai_auth 与 ai_ws_params 共用。
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 对排序后的 "key=value&..." 参数串计算 HMAC-MD5 V2 签名
 * @param[in] access_key_id 访问密钥标识
 * @param[in] access_key_secret 访问密钥（HMAC 密钥）
 * @param[in] access_nonce 随机 nonce
 * @param[in] access_timestamp 毫秒时间戳字符串
 * @param[in] bot_id Bot 标识；getToken 变体传 NULL
 * @param[out] hexdigest 33 字节缓冲区：32 个十六进制字符加 NUL
 * @return 成功返回 0；参数、内存分配或 mbedtls 失败时返回负值
 */
int ai_crypto_signature(char *access_key_id, char *access_key_secret, char *access_nonce,
                        char *access_timestamp, char *bot_id, char hexdigest[33]);

/**
 * @brief 计算缓冲区 MD5 并输出小写十六进制摘要
 *
 * @param[in] data 输入字节
 * @param[in] len 输入长度
 * @param[out] hash 33 字节缓冲区：32 个十六进制字符加 NUL
 *
 * @return 成功返回 0
 */
int ai_crypto_md5_hex(const char *data, int len, char hash[33]);

#ifdef __cplusplus
}
#endif
