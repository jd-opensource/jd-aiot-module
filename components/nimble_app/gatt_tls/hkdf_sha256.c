/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include <string.h>

#include "joyinside_err.h"

#define USE_MBEDTLS_LIB

#if USE_TINYCRYPT_LIB

#include <tinycrypt/constants.h>
#include "tinycrypt/hmac.h"

#define	SHA256_MD_VALUE_SIZE		(32) 

static int tc_hmac(const unsigned char *key, unsigned int keylen,
            	   const unsigned char *input, unsigned int ilen,
                   unsigned char *output)
{
	int ret = TC_CRYPTO_SUCCESS;
	struct tc_hmac_state_struct hamc_sha256;

    ret = tc_hmac_set_key(&hamc_sha256, key, keylen);
	if (ret != TC_CRYPTO_SUCCESS)
	{
		return ret;
	}
	
    ret = tc_hmac_init(&hamc_sha256);
	if (ret != TC_CRYPTO_SUCCESS)
	{
		return ret;
	}

    ret = tc_hmac_update(&hamc_sha256, input, ilen);
	if (ret != TC_CRYPTO_SUCCESS)
	{
		return ret;
	}

    ret = tc_hmac_final(output, SHA256_MD_VALUE_SIZE, &hamc_sha256);
	if (ret != TC_CRYPTO_SUCCESS)
	{
		return ret;
	}

	return TC_CRYPTO_SUCCESS;
}

#elif defined USE_MBEDTLS_LIB
#include <mbedtls/md.h>
#include <mbedtls/hkdf.h>
#endif



int custom_hkdf_sha256(const unsigned char *salt, unsigned int salt_len, 
				   const unsigned char *ikm, unsigned int ikm_len,
                   const unsigned char *info, unsigned int info_len,
                   unsigned char *okm, unsigned int okm_len)
{
#if USE_USE_TINYCRYPT_LIB
	int ret = TC_CRYPTO_SUCCESS;
	unsigned char null_salt[SHA256_MD_VALUE_SIZE] = { '\0' };
	unsigned char prk[SHA256_MD_VALUE_SIZE];
	unsigned int where = 0;
    unsigned int n;
    unsigned int t_len = 0;
    unsigned int i;
	unsigned char t[SHA256_MD_VALUE_SIZE];
	struct tc_hmac_state_struct hamc_sha256;

	if (okm == NULL)
	{
		return TC_CRYPTO_FAIL;
	}
	
    if (salt == NULL)
    {
        if(salt_len != 0)
        {
            return TC_CRYPTO_FAIL;
        }

        salt = null_salt;
        salt_len = SHA256_MD_VALUE_SIZE;
    }

	ret = tc_hmac(salt, salt_len, ikm, ikm_len, prk);
	if (ret != TC_CRYPTO_SUCCESS)
	{
		return ret;
	}

	if (info == NULL)
    {
        info = (const unsigned char *) "";
        info_len = 0;
    }

	n = okm_len / SHA256_MD_VALUE_SIZE;

    if( (okm_len % SHA256_MD_VALUE_SIZE) != 0 )
    {
        n++;
    }

	/*
     * Per RFC 5869 Section 2.3, okm_len must not exceed
     * 255 times the hash length
     */
    if( n > 255 )
    {
        return TC_CRYPTO_FAIL;
    }

	for( i = 1; i <= n; i++ )
    {
		unsigned int num_to_copy;
        unsigned char c = i & 0xff;

		ret = tc_hmac_set_key(&hamc_sha256, prk, SHA256_MD_VALUE_SIZE);
		if (ret != TC_CRYPTO_SUCCESS)
		{
			return ret;
		}
		
		ret = tc_hmac_init(&hamc_sha256);
		if (ret != TC_CRYPTO_SUCCESS)
		{
			return ret;
		}

		ret = tc_hmac_update(&hamc_sha256, t, t_len);
		if (ret != TC_CRYPTO_SUCCESS)
		{
			return ret;
		}

		ret = tc_hmac_update(&hamc_sha256, info, info_len);
		if (ret != TC_CRYPTO_SUCCESS)
		{
			return ret;
		}

		ret = tc_hmac_update(&hamc_sha256, &c, 1);
		if (ret != TC_CRYPTO_SUCCESS)
		{
			return ret;
		}
		
		ret = tc_hmac_final(t, sizeof(t), &hamc_sha256);
		if (ret != TC_CRYPTO_SUCCESS)
		{
			return ret;
		}

		num_to_copy = i != n ? SHA256_MD_VALUE_SIZE : okm_len - where;
        memcpy( okm + where, t, num_to_copy );
        where += SHA256_MD_VALUE_SIZE;
        t_len = SHA256_MD_VALUE_SIZE;
	}

	return TC_CRYPTO_SUCCESS;
#elif defined USE_MBEDTLS_LIB

	const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
	int ret = mbedtls_hkdf(md,
                       salt, salt_len,
                       ikm, ikm_len,
                       info, info_len,
                       okm, okm_len);
	return ret;
#endif
}				   
