#include "ai_crypto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>

#include "mbedtls/md.h"
#include "mbedtls/md5.h"

#include "app_mem.h"

/* 参与签名的字段名，下标与字段值数组 values 一一对应。 */
static const char *const k_sign_keys[] =
{
    "accessVersion",
    "accessTimestamp",
    "accessNonce",
    "accessKeyId",
    "botId",
};

/* 签名字段个数，直接由字段名表长度推导，表加项时自动同步。 */
#define SIGN_KEY_MAX ((int)(sizeof(k_sign_keys) / sizeof(k_sign_keys[0])))

/**
 * @brief 计算输入数据的 MD5，并输出 32 位小写十六进制摘要。
 * @param[in] data 参与摘要计算的输入字节起始地址。
 * @param[in] len 参与摘要计算的输入字节数。
 * @param[out] hash 接收 32 个十六进制字符及末尾 NUL 的 33 字节缓冲区。
 * @return 固定返回 0，表示摘要处理流程已经完成。
 */
int ai_crypto_md5_hex(const char *data, int len, char hash[33])
{
    /* 保存 mbedTLS 计算得到的 16 字节 MD5 二进制摘要。 */
    unsigned char digest[16] =
    {
        0
    };
    /* 保存本次 MD5 运算的 mbedTLS 上下文。 */
    mbedtls_md5_context ctx;

    mbedtls_md5_init(&ctx);
    mbedtls_md5_starts(&ctx);
    mbedtls_md5_update(&ctx, (const unsigned char *)data, len);
    mbedtls_md5_finish(&ctx, digest);
    mbedtls_md5_free(&ctx);

    /* i 表示当前编码的 MD5 摘要字节下标。 */
    for (int i = 0; i < 16; i++)
    {
        snprintf(hash + (i * 2), 33 - (i * 2), "%02x", digest[i]);
    }

    hash[32] = '\0';
    return 0;
}

/* 按字符串字典序比较两个字段名指针，供 qsort 排序使用。 */
static int compare_keys(const void *a, const void *b)
{
    /* 将 qsort 的第一个无类型元素地址解释为字符串指针地址。 */
    const char **ia = (const char **)a;
    /* 将 qsort 的第二个无类型元素地址解释为字符串指针地址。 */
    const char **ib = (const char **)b;

    return strcmp(*ia, *ib);
}

/* 为每个字段名分配小写副本，并累计待签名参数串所需的最大长度。 */
static int sign_build_lower_keys(char *lower_keys[], char *values[], int count, int *max_len)
{
    for (int i = 0; i < count; i++)
    {
        lower_keys[i] = (char *)app_mem_alloc(strlen(k_sign_keys[i]) + 1);

        /* 当前小写字段名缓冲区分配失败时交给调用方释放已分配的部分。 */
        if (!lower_keys[i])
        {
            return -2;
        }

        strcpy(lower_keys[i], k_sign_keys[i]);

        /* 转成小写，排序后决定拼接顺序。 */
        for (char *p = lower_keys[i]; *p; p++)
        {
            *p = tolower((unsigned char)*p);
        }

        *max_len += strlen(k_sign_keys[i]) + strlen(values[i]) + 2;
    }
    return 0;
}

/* 释放已分配的小写字段名副本。 */
static void sign_free_lower_keys(char *lower_keys[], int count)
{
    for (int i = 0; i < count; i++)
    {
        /* 当前小写字段名缓冲区已成功分配时才执行释放。 */
        if (lower_keys[i])
        {
            app_mem_free(lower_keys[i]);
        }
    }
}

/* 找出与当前已排序字段名对应的原始字段值。 */
static const char *sign_find_value(char *lower_keys[], char *values[], int count, int i)
{
    for (int j = 0; j < count; j++)
    {
        /* 原始字段名忽略大小写等于当前已排序字段名时返回对应字段值。 */
        if (strcasecmp(k_sign_keys[j], lower_keys[i]) == 0)
        {
            return values[j];
        }
    }
    return NULL;
}

/* 按小写字段名排序，并把“键=值”用 & 连接成待签名参数串。 */
static char *sign_join_params(char *lower_keys[], char *values[], int count, int max_len)
{
    qsort(lower_keys, count, sizeof(char *), compare_keys);

    char *joint_str = (char *)app_mem_alloc(max_len);

    /* 待签名参数串缓冲区分配失败时由调用方返回分配错误。 */
    if (!joint_str)
    {
        return NULL;
    }
    memset(joint_str, 0x00, max_len);

    /* 按排序后的字段名逐个追加“键=值”。 */
    for (int i = 0; i < count; i++)
    {
        const char *value = sign_find_value(lower_keys, values, count, i);

        /* 字段名与字段值一一对应，找不到值时跳过该字段。 */
        if (!value)
        {
            continue;
        }

        snprintf(joint_str + strlen(joint_str), max_len - strlen(joint_str), "%s=%s", lower_keys[i], value);

        /* 当前字段不是最后一项时，在其后追加参数分隔符。 */
        if (i < (count - 1))
        {
            joint_str[strlen(joint_str)] = '&';
        }
    }
    return joint_str;
}

/* 用访问密钥对参数串做 HMAC-MD5，输出 16 字节摘要。 */
static int sign_hmac_md5(const char *access_key_secret, const char *joint_str, unsigned char digest[16])
{
    /* 保存本次 HMAC-MD5 运算的通用 mbedTLS 摘要上下文。 */
    mbedtls_md_context_t ctx;
    mbedtls_md_init(&ctx);

    /* 指向 mbedTLS 提供的 MD5 算法描述信息。 */
    const mbedtls_md_info_t *md_info = mbedtls_md_info_from_type(MBEDTLS_MD_MD5);

    /* 保存本次 HMAC 运算的错误码，0 表示摘要已经可用。 */
    int ret = 0;

    /* mbedTLS 未能按 MD5 算法和 HMAC 模式配置上下文时返回初始化错误。 */
    if (mbedtls_md_setup(&ctx, md_info, 1) != 0)
    {
        ret = -3;
    }
    /* 未能使用访问密钥启动 HMAC 运算时返回启动错误。 */
    else if (mbedtls_md_hmac_starts(&ctx, (const unsigned char *)access_key_secret,
                                    strlen(access_key_secret)) != 0)
    {
        ret = -4;
    }
    /* 未能把完整待签名参数串送入 HMAC 运算时返回更新错误。 */
    else if (mbedtls_md_hmac_update(&ctx, (const unsigned char *)joint_str, strlen(joint_str)) != 0)
    {
        ret = -5;
    }
    /* 未能完成 HMAC 运算并输出二进制摘要时返回结束错误。 */
    else if (mbedtls_md_hmac_finish(&ctx, digest) != 0)
    {
        ret = -6;
    }

    mbedtls_md_free(&ctx);
    return ret;
}

/* 把 16 字节摘要写成 32 个十六进制字符。 */
static void sign_digest_to_hex(const unsigned char digest[16], char hexdigest[33])
{
    for (int i = 0; i < 16; i++)
    {
        snprintf(hexdigest + 2 * i, 33 - (2 * i), "%02x", digest[i]);
    }
    hexdigest[32] = '\0';
}

/* 算出 HMAC-MD5 摘要，并把摘要写成 32 个十六进制字符的签名。 */
static int sign_joint_to_hex(const char *access_key_secret, const char *joint_str, char hexdigest[33])
{
    /* 保存最终生成的 16 字节 HMAC-MD5 二进制摘要。 */
    unsigned char digest[16] =
    {
        0
    };

    int ret = sign_hmac_md5(access_key_secret, joint_str, digest);

    /* 摘要有效时才写出十六进制签名。 */
    if (ret == 0)
    {
        sign_digest_to_hex(digest, hexdigest);
    }
    return ret;
}

/* 生成参数串并算签名，中途失败时由调用方统一释放字段名副本。 */
static int sign_calc_joint_digest(const char *access_key_secret,
                                  char *values[],
                                  char *lower_keys[],
                                  int count,
                                  char hexdigest[33])
{
    /* 第 1 步：小写字段名副本与参数串长度。 */
    int max_len = 0;
    int ret = sign_build_lower_keys(lower_keys, values, count, &max_len);

    /* 第 2 步：排序并拼接待签名参数串。 */
    char *joint_str = NULL;
    if (ret == 0)
    {
        joint_str = sign_join_params(lower_keys, values, count, max_len);

        /* 参数串缓冲区分配失败时返回内存错误。 */
        if (!joint_str)
        {
            ret = -2;
        }
    }

    /* 第 3 步：HMAC-MD5 并输出十六进制签名。 */
    if (ret == 0)
    {
        ret = sign_joint_to_hex(access_key_secret, joint_str, hexdigest);
    }

    /* 收尾：参数串已分配时释放。 */
    if (joint_str)
    {
        app_mem_free(joint_str);
    }
    return ret;
}

/**
 * @brief 规范化并排序云端 V2 参数，然后生成 HMAC-MD5 十六进制签名。
 * @param[in] access_key_id 参与签名的访问密钥标识，不得为 NULL。
 * @param[in] access_key_secret 执行 HMAC 的访问密钥，不得为 NULL。
 * @param[in] access_nonce 参与签名的随机数，不得为 NULL。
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
                        char hexdigest[33])
{
    /* 访问密钥标识为空、HMAC 密钥为空、随机数为空或时间戳为空时均无法生成签名。 */
    if (!access_key_id || !access_key_secret || !access_nonce || !access_timestamp)
    {
        return -1;
    }

    /* 字段名与字段值按相同下标对应，字段数由是否提供机器人标识决定。 */
    char *values[SIGN_KEY_MAX] =
    {
        "V2", access_timestamp, access_nonce, access_key_id, bot_id
    };
    char *lower_keys[SIGN_KEY_MAX] =
    {
        0
    };
    int calc_count = bot_id ? SIGN_KEY_MAX : (SIGN_KEY_MAX - 1);

    /* 第 1 步：生成参数串并做 HMAC-MD5，输出十六进制签名。 */
    int ret = sign_calc_joint_digest(access_key_secret, values, lower_keys, calc_count, hexdigest);

    /* 收尾：释放小写字段名副本。 */
    sign_free_lower_keys(lower_keys, calc_count);
    return ret;
}
