#include "ai_crypto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>

#include "mbedtls/md.h"
#include "mbedtls/md5.h"

#include "app_mem.h"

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

/**
 * @brief 按字符串字典序比较两个参数键，供 qsort 排序使用。
 * @param[in] a 指向第一个待比较键指针的地址。
 * @param[in] b 指向第二个待比较键指针的地址。
 * @return 小于、等于或大于零分别表示第一个键小于、等于或大于第二个键。
 */
static int compare_keys(const void *a, const void *b)
{
    /* 将 qsort 的第一个无类型元素地址解释为字符串指针地址。 */
    const char **ia = (const char **)a;
    /* 将 qsort 的第二个无类型元素地址解释为字符串指针地址。 */
    const char **ib = (const char **)b;

    return strcmp(*ia, *ib);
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

    /* 记录本次签名字段数：提供机器人标识时为五项，否则为四项。 */
    int calc_count = bot_id ? 5 : 4;

    /* 保存参与签名的原始字段名，并与 values 使用相同下标对应。 */
    char *keys[] =
    {
        "accessVersion", "accessTimestamp", "accessNonce", "accessKeyId", "botId"
    };
    /* 保存各原始字段名对应的字段值。 */
    char *values[5];
    /* 保存动态分配的小写字段名，排序后决定拼接顺序。 */
    char *lower_keys[5] =
    {
        0
    };
    /* 指向动态分配的完整待签名参数串。 */
    char *joint_str = NULL;
    /* 遍历字段名字符并执行小写转换的游标。 */
    char *p = NULL;
    /* 累计待签名参数串所需的最大缓冲区长度。 */
    int max_len = 0;
    /* 保存函数最终返回的签名处理结果码。 */
    int ret = 0;
    /* 表示当前处理或释放的小写字段下标。 */
    int i;
    /* 表示为已排序字段查找原始字段值时的候选下标。 */
    int j;

    values[0] = "V2";
    values[1] = access_timestamp;
    values[2] = access_nonce;
    values[3] = access_key_id;
    values[4] = bot_id;

    for (i = 0; i < calc_count; i++)
    {
        lower_keys[i] = (char *)app_mem_alloc(strlen(keys[i]) + 1);

        /* 当前小写字段名缓冲区分配失败时终止构造并进入统一释放流程。 */
        if (!lower_keys[i])
        {
            ret = -2;
            goto finish;
        }

        strcpy(lower_keys[i], keys[i]);

        for (p = lower_keys[i]; *p; p++)
        {
            *p = tolower((unsigned char)*p);
        }

        max_len += strlen(keys[i]) + strlen(values[i]) + 2;
    }

    qsort(lower_keys, calc_count, sizeof(char *), compare_keys);

    joint_str = (char *)app_mem_alloc(max_len);

    /* 待签名参数串缓冲区分配失败时终止拼接并进入统一释放流程。 */
    if (!joint_str)
    {
        ret = -2;
        goto finish;
    }

    memset(joint_str, 0x00, max_len);

    for (i = 0; i < calc_count; i++)
    {
        for (j = 0; j < calc_count; j++)
        {
            /* 当前原始字段名忽略大小写后等于当前已排序字段名时，拼接对应键值。 */
            if (strcasecmp(keys[j], lower_keys[i]) == 0)
            {
                snprintf(joint_str + strlen(joint_str), max_len - strlen(joint_str), "%s=%s", lower_keys[i], values[j]);

                /* 当前字段不是排序后的最后一项时，在其后追加参数分隔符。 */
                if (i < (calc_count - 1))
                {
                    joint_str[strlen(joint_str)] = '&';
                }

                break;
            }
        }
    }

    /* 保存最终生成的 16 字节 HMAC-MD5 二进制摘要。 */
    unsigned char digest[16];
    /* 保存本次 HMAC-MD5 运算的通用 mbedTLS 摘要上下文。 */
    mbedtls_md_context_t ctx;
    /* 指向 mbedTLS 提供的 MD5 算法描述信息。 */
    const mbedtls_md_info_t *md_info;

    mbedtls_md_init(&ctx);
    md_info = mbedtls_md_info_from_type(MBEDTLS_MD_MD5);

    /* mbedTLS 未能按 MD5 算法和 HMAC 模式配置上下文时返回初始化错误。 */
    if (mbedtls_md_setup(&ctx, md_info, 1) != 0)
    {
        ret = -3;
        goto finish_md;
    }

    /* mbedTLS 未能使用访问密钥启动 HMAC 运算时返回启动错误。 */
    if (mbedtls_md_hmac_starts(&ctx, (const unsigned char *)access_key_secret, strlen(access_key_secret)) != 0)
    {
        ret = -4;
        goto finish_md;
    }

    /* mbedTLS 未能把完整待签名参数串送入 HMAC 运算时返回更新错误。 */
    if (mbedtls_md_hmac_update(&ctx, (const unsigned char *)joint_str, strlen(joint_str)) != 0)
    {
        ret = -5;
        goto finish_md;
    }

    /* mbedTLS 未能完成 HMAC 运算并输出二进制摘要时返回结束错误。 */
    if (mbedtls_md_hmac_finish(&ctx, digest) != 0)
    {
        ret = -6;
        goto finish_md;
    }

    for (i = 0; i < 16; i++)
    {
        snprintf(hexdigest + 2 * i, 33 - (2 * i), "%02x", digest[i]);
    }

    hexdigest[32] = '\0';

finish_md:
    mbedtls_md_free(&ctx);

finish:
    for (i = 0; i < calc_count; i++)
    {
        /* 当前小写字段名缓冲区已成功分配时才执行释放。 */
        if (lower_keys[i])
        {
            app_mem_free(lower_keys[i]);
        }
    }

    /* 待签名参数串缓冲区已成功分配时才执行释放。 */
    if (joint_str)
    {
        app_mem_free(joint_str);
    }

    return ret;
}
