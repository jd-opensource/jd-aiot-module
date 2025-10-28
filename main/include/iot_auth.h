#ifndef __GET_CERT_H__
#define __GET_CERT_H__

/**
 * @brief 获取证书，使用HMAC-SHA256签名算法
 *
 * @param cert_token 证书令牌，不能为NULL或空字符串
 * @return int 返回值：
 *         0: 成功
 *        -1: HMAC签名失败
 *        -2: 十六进制转换失败
 *        -3: cert_token参数为空
 *        -4: cert_token为空字符串
 */
int post_cert(const char *cert_token);

int post_access_token(void);

void connect_cloud(void);

#endif