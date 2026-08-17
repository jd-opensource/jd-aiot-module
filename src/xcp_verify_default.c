#include <stdio.h>
#include <string.h>

#include "hal_log.h"

#include "cJSON.h"

#include "mbedtls/ecdh.h"
#include "mbedtls/ecp.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ctr_drbg.h"

#include "mbedtls/hkdf.h"
#include "mbedtls/chachapoly.h"
#include "mbedtls/platform_util.h"

#include "curve25519_dh.h"
#include "ed25519.h"

extern const mbedtls_md_info_t mbedtls_sha512_info;

#define INIT_MESSAGE    "{\"iq\":{\"id\":\"%u#1\",\"type\":\"query\",\"method\":\"urn:xiot:initialize\",\"content\":{\"version\":\"1.0\",\"authentication\":\"device-type\"}}}"
#define VERIFY_START    "{\"iq\":{\"id\":\"%u#2\",\"type\":\"query\",\"method\":\"urn:xiot:verify-start\",\"content\":{\"public-key\":\"%s\"}}}"
#define VERIFY_FINISH   "{\"iq\":{\"id\":\"%u#3\",\"type\":\"query\",\"method\":\"urn:xiot:verify-finish\",\"content\":{\"device-id\":\"%s\",\"device-type\":\"%s\",\"signature\":\"%s\",\"codec\":1}}}"
#if(XCP_CONNECT_MODE == XCP_TLS_PSK_MODE)
#define XCP_TLS_PSK_HANDSHAKE    "{\"iq\":{\"id\":\"%u#1\",\"type\":\"query\",\"method\":\"urn:xiot:handshake\",\"content\":{\"device-id\":\"%s\",\"device-type\":\"%s\",\"product-id\":\"%s\"}}}"
#endif
#define INIT_METHOD                 "urn:xiot:initialize"
#define VERIFY_START_METHOD         "urn:xiot:verify-start"
#define VERIFY_FINISH_METHOD        "urn:xiot:verify-finish"
#if(XCP_CONNECT_MODE == XCP_TLS_PSK_MODE)
#define XCP_TLS_PSK_HANDSHAKE_METHOD    	"urn:xiot:handshake"
#endif
#define Session_Verify_Encrypt_Salt         "Session-Verify-Encrypt-Salt"
#define Session_Verify_Encrypt_Info         "Session-Verify-Encrypt-Info"

#define SERVER_NONCE                        "SV-Msg02"
#define CLIENT_NONCE                        "SV-Msg03"

#define Session_Encrypt_Salt                "Session-Encryption-Salt"
#define Session_D2S_Encryption_Info         "Session-D2S-Encryption-Info"
#define Session_S2D_Encryption_Info         "Session-S2D-Encryption-Info"


#define CJSON_PARSE_AND_CHECK(buf, len, check_type, fail_call) \
cJSON *root; \
do { \
    root = cJSON_ParseWithLengthOpts(buf, len, NULL, 0); \
    if (root == NULL || !check_type(root)) { \
        hal_log_warn("[%s:%d] cJSON parse fail\n", __func__, __LINE__); \
        fail_call; \
    } \
} while (0)

#define CJSON_GET_FIELD_AND_CHECK_TYPE(par, field, check_type, fail_call) \
cJSON *field; \
do { \
    field = cJSON_GetObjectItem(par, #field); \
    if (field == NULL || !check_type(field)) { \
        hal_log_warn("[%s:%d] field %s not find or type not match", __func__, __LINE__, #field); \
        fail_call; \
    } \
} while (0)

#define CJSON_GET_CHILD_AND_CHECK_TYPE(par, child, field_name, check_type, fail_call) \
do { \
    child = cJSON_GetObjectItem(par, field_name); \
    if (child == NULL || !check_type(child)) { \
        hal_log_warn("[%s:%d] field %s not find or type not match", __func__, __LINE__, field_name); \
        fail_call; \
    } \
} while (0)

int init_message_create(char *buf, int len, unsigned int timestamp)
{
    if (buf == NULL || len <= 0) {
        return -1;
    }
    int ret = snprintf(buf, len, INIT_MESSAGE, timestamp);
    if (ret < 0 || ret >= len) {
        hal_log_warn("snprintf truncated (ret=%d, len=%d)", ret, len);
        return -1;
    }
    return ret;
}

int verify_start_message_create(char *buf, int len, unsigned int timestamp, const char *publick_key)
{
    if (buf == NULL || len <= 0 || publick_key == NULL) {
        return -1;
    }
    int ret = snprintf(buf, len, VERIFY_START, timestamp, publick_key);
    if (ret < 0 || ret >= len) {
        hal_log_warn("snprintf truncated (ret=%d, len=%d)", ret, len);
        return -1;
    }
    return ret;
}

int verify_finish_message_create(char *buf, int len, unsigned int timestamp, const char *did, const char *dev_type, const char *signature_base64)
{
    if (buf == NULL || len <= 0 || did == NULL || dev_type == NULL || signature_base64 == NULL) {
        return -1;
    }
    int ret = snprintf(buf, len, VERIFY_FINISH, timestamp, did, dev_type, signature_base64);
    if (ret < 0 || ret >= len) {
        hal_log_warn("snprintf truncated (ret=%d, len=%d)", ret, len);
        return -1;
    }
    return ret;
}

#if(XCP_CONNECT_MODE == XCP_TLS_PSK_MODE)
int xcp_tls_psk_handshake_message_create(char *buf, int len, unsigned int timestamp, const char *did, const char *dev_type, int product_id)
{
	char product_id_str[10] = {0};
	if (buf == NULL || len <= 0 || did == NULL || dev_type == NULL) {
		return -1;
	}
	snprintf(product_id_str, sizeof(product_id_str), "%d", product_id);
    int ret = snprintf(buf, len, XCP_TLS_PSK_HANDSHAKE, timestamp, did, dev_type, product_id_str);
    if (ret < 0 || ret >= len) {
        hal_log_warn("[%s:%d] snprintf truncated (ret=%d, len=%d)", __func__, __LINE__, ret, len);
        return -1;
    }
    return ret;
}
#endif

/*
{
    "iq":{
        "id":"1685673924923#1",
        "type":"result",
        "method":"urn:xiot:initialize"
    }
}
*/
int server_init_message_check(const char *buf, int len)
{
    int ret = -1;
    CJSON_PARSE_AND_CHECK(buf, len, cJSON_IsObject, return -1);
    CJSON_GET_FIELD_AND_CHECK_TYPE(root, iq, cJSON_IsObject, goto end);
    CJSON_GET_FIELD_AND_CHECK_TYPE(iq, method, cJSON_IsString, goto end);
    if (strcmp(cJSON_GetStringValue(method), INIT_METHOD)) {
        hal_log_warn("method(%s) is not match %s", cJSON_GetStringValue(method), INIT_METHOD);
        goto end;
    }

    ret = 0;

end:
    cJSON_Delete(root);
    return ret;
}

/*
{
    "iq":{
        "id":"1685673924960#2",
        "type":"result",
        "method":"urn:xiot:verify-start",
        "content":{
            "public-key":"G7g7GRbUxbHDaJHqKIrimaFD8mNl9P71YowPtc3p7Q4=",
            "signature":"6rqvn2OUymK3FmhyLiP3FMT3rQvwS92BpwXn85mR/4rzn59el2RvIShKaa8mfrNt4wVcbJc+QY7PKsZeLfXO5JZScfOIm609MBCqNd0p3OE="
        }
    }
}
*/
int server_verify_start_message_check(const char *buf, int len, char **server_pub_key, char **server_signature)
{
    int ret = -1;
    if (server_pub_key == NULL || server_signature == NULL) {
        hal_log_err("invalid output parameter");
        return -1;
    }
    *server_pub_key = NULL;
    *server_signature = NULL;

    char *pub_key_dup = NULL;
    char *signature_dup = NULL;

    CJSON_PARSE_AND_CHECK(buf, len, cJSON_IsObject, return -1);
    CJSON_GET_FIELD_AND_CHECK_TYPE(root, iq, cJSON_IsObject, goto end);
    CJSON_GET_FIELD_AND_CHECK_TYPE(iq, method, cJSON_IsString, goto end);
    CJSON_GET_FIELD_AND_CHECK_TYPE(iq, content, cJSON_IsObject, goto end);
    CJSON_GET_FIELD_AND_CHECK_TYPE(content, signature, cJSON_IsString, goto end);
    cJSON *public_key;
    CJSON_GET_CHILD_AND_CHECK_TYPE(content, public_key, "public-key", cJSON_IsString, goto end);

    if (strcmp(cJSON_GetStringValue(method), VERIFY_START_METHOD)) {
        hal_log_warn("method(%s) is not match %s", cJSON_GetStringValue(method), VERIFY_START_METHOD);
        goto end;
    }

    pub_key_dup = strdup(cJSON_GetStringValue(public_key));
    signature_dup = strdup(cJSON_GetStringValue(signature));
    if (pub_key_dup == NULL || signature_dup == NULL) {
        hal_log_err("strdup fail");
        free(pub_key_dup);
        free(signature_dup);
        goto end;
    }

    /* commit to caller only after both allocations succeed; caller frees both */
    *server_pub_key = pub_key_dup;
    *server_signature = signature_dup;
    ret = 0;

end:
    cJSON_Delete(root);
    return ret;
}


/*
{
    "iq":{
        "id":"1685673924981#3",
        "type":"result",
        "method":"urn:xiot:verify-finish"
    }
}
*/
int server_verify_finsh_check(const char *buf, int len)
{
    int ret = -1;
    CJSON_PARSE_AND_CHECK(buf, len, cJSON_IsObject, return -1);
    CJSON_GET_FIELD_AND_CHECK_TYPE(root, iq, cJSON_IsObject, goto end);
    CJSON_GET_FIELD_AND_CHECK_TYPE(iq, method, cJSON_IsString, goto end);
    if (strcmp(cJSON_GetStringValue(method), VERIFY_FINISH_METHOD)) {
        hal_log_warn("method(%s) is not match %s", cJSON_GetStringValue(method), VERIFY_FINISH_METHOD);
        goto end;
    }

    ret = 0;
end:
    cJSON_Delete(root);
    return ret;
}

/*
{
    "iq": {
        "type": "result",
        "method": "urn:xiot:handshake",
        "id": "4001"
    }
}
*/
#if(XCP_CONNECT_MODE == XCP_TLS_PSK_MODE)
int xcp_tls_psk_handshake_verify_check(const char *buf, int len)
{
    int ret = -1;
    CJSON_PARSE_AND_CHECK(buf, len, cJSON_IsObject, return -1);
    CJSON_GET_FIELD_AND_CHECK_TYPE(root, iq, cJSON_IsObject, goto end);
    CJSON_GET_FIELD_AND_CHECK_TYPE(iq, method, cJSON_IsString, goto end);
    if (strcmp(cJSON_GetStringValue(method), XCP_TLS_PSK_HANDSHAKE_METHOD)) {
        hal_log_warn("method(%s) is not match %s", cJSON_GetStringValue(method), XCP_TLS_PSK_HANDSHAKE_METHOD);
        goto end;
    }

    ret = 0;
end:
    cJSON_Delete(root);
    return ret;
}
#endif

int curve25519_create_key(unsigned char public_key[32], unsigned char secret_key[32])
{
#if 0
    mbedtls_ecdh_context ctx;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context ctr_drbg;

    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&ctr_drbg);
    mbedtls_ctr_drbg_seed(&ctr_drbg, mbedtls_entropy_func, &entropy, 0, 0);

    mbedtls_ecdh_init(&ctx);

    mbedtls_ecp_group_load(&ctx.grp, MBEDTLS_ECP_DP_CURVE25519);
    mbedtls_ecdh_gen_public(&ctx.grp, &ctx.d, &ctx.Q, mbedtls_ctr_drbg_random, &ctr_drbg);

    mbedtls_mpi_write_binary_le(&ctx.Q.X, public_key, 32);
    mbedtls_mpi_write_binary_le(&ctx.d, secret_key, 32);

    mbedtls_ctr_drbg_free(&ctr_drbg);
    mbedtls_entropy_free(&entropy);
    mbedtls_ecdh_free(&ctx);
    return 0;
#else
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context ctr_drbg;
    int ret;

    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&ctr_drbg);

    ret = mbedtls_ctr_drbg_seed(&ctr_drbg, mbedtls_entropy_func, &entropy, NULL, 0);
    if (ret != 0) {
        hal_log_err("mbedtls_ctr_drbg_seed fail, ret(-0x%04x)", -ret);
        goto fail;
    }

    ret = mbedtls_ctr_drbg_random(&ctr_drbg, secret_key, 32);
    if (ret != 0) {
        hal_log_err("mbedtls_ctr_drbg_random fail, ret(-0x%04x)", -ret);
        goto fail;
    }

    mbedtls_ctr_drbg_free(&ctr_drbg);
    mbedtls_entropy_free(&entropy);
    curve25519_dh_CalculatePublicKey(public_key, secret_key);
    return 0;

fail:
    mbedtls_platform_zeroize(secret_key, 32);
    mbedtls_platform_zeroize(public_key, 32);
    mbedtls_ctr_drbg_free(&ctr_drbg);
    mbedtls_entropy_free(&entropy);
    return ret;
#endif
}

void curve25519_generate_shared_key(unsigned char secret_key[32], const unsigned char server_pub_key[32], unsigned char share_key[32])
{
#if 1
    curve25519_dh_CreateSharedKey(share_key, server_pub_key, secret_key);
#else
    mbedtls_ecdh_context ctx;
    mbedtls_ecdh_init(&ctx);
    mbedtls_ecp_group_load(&ctx.grp, MBEDTLS_ECP_DP_CURVE25519);

    mbedtls_mpi_read_binary_le(&ctx.d, secret_key, 32);
    mbedtls_mpi_lset(&ctx.Qp.Z, 1);
    mbedtls_mpi_read_binary_le(&ctx.Qp.X, server_pub_key, 32);

    size_t olen;
    mbedtls_ecdh_calc_secret(&ctx, &olen, share_key, 32, 0, 0);
    mbedtls_ecdh_free(&ctx);
#endif
}

void hdkf_sha1_generate_verfiky(const unsigned char share_key[32], unsigned char verify_key[32])
{
    mbedtls_hkdf(&mbedtls_sha512_info, (const uint8_t *)Session_Verify_Encrypt_Salt, strlen(Session_Verify_Encrypt_Salt), share_key, 32,
                  (const uint8_t *)Session_Verify_Encrypt_Info, strlen(Session_Verify_Encrypt_Info), verify_key, 32);
}

int chacha20Poly1305_decode_signature(unsigned char verify_key[32], const unsigned char signature[80], unsigned char out_sig[64])
{
    mbedtls_chachapoly_context ctx;
    mbedtls_chachapoly_init(&ctx);
    mbedtls_chachapoly_setkey(&ctx, verify_key);

    char nonce[13] = {0};
    const unsigned char *tag = signature + 64;
    strcpy(nonce + 4, SERVER_NONCE);
    int ret = mbedtls_chachapoly_auth_decrypt(&ctx, 64, (uint8_t *)nonce, NULL, 0, tag, signature, out_sig);
    mbedtls_chachapoly_free(&ctx);
    return ret;
}

int ed25519_verify_signature(const unsigned char our_pk[32], const unsigned char srv_pk[32], const unsigned char srvLTPK[32], const unsigned char signature[64])
{
    unsigned char session[64];
    memcpy(session, our_pk, 32);
    memcpy(session + 32, srv_pk, 32);
    return ed25519_verify(signature, session, 64, srvLTPK);
}

void ed25519_generate_signature(const unsigned char our_pk[32],
                                const unsigned char srv_pk[32],
                                const unsigned char devLTPK[32],
                                const unsigned char devLTSK[32],
                                unsigned char signature[64])
{
    unsigned char session[64];
    memcpy(session, our_pk, 32);
    memcpy(session + 32, srv_pk, 32);
    ed25519_sign(signature, session, 64, devLTPK, devLTSK);
}

int chacha20Poly1305_encode_signature(unsigned char verify_key[32], const unsigned char signature[64], unsigned char out_sig[80])
{
    mbedtls_chachapoly_context ctx;
    mbedtls_chachapoly_init(&ctx);
    mbedtls_chachapoly_setkey(&ctx, verify_key);

    char nonce[13] = {0};
    strcpy(nonce + 4, CLIENT_NONCE);

    unsigned char *tag = out_sig + 64;
    int ret = mbedtls_chachapoly_encrypt_and_tag(&ctx, 64, (uint8_t *)nonce, NULL, 0, signature, out_sig, tag);
    mbedtls_chachapoly_free(&ctx);
    return ret;
}

int chacha20Poly1305_encode_did(unsigned char verify_key[32], const unsigned char *did, int len, unsigned char *out_did)
{
    mbedtls_chachapoly_context ctx;
    mbedtls_chachapoly_init(&ctx);
    mbedtls_chachapoly_setkey(&ctx, verify_key);

    char nonce[13] = {0};
    strcpy(nonce + 4, CLIENT_NONCE);

    unsigned char *tag = out_did + len;
    int ret = mbedtls_chachapoly_encrypt_and_tag(&ctx, len, (uint8_t *)nonce, NULL, 0, did, out_did, tag);
    mbedtls_chachapoly_free(&ctx);
    return ret;
}

int chacha20Poly1305_encode_devtype(unsigned char verify_key[32], const unsigned char *devtype, int len, unsigned char *out_devtype)
{
    mbedtls_chachapoly_context ctx;
    mbedtls_chachapoly_init(&ctx);
    mbedtls_chachapoly_setkey(&ctx, verify_key);

    char nonce[13] = {0};
    strcpy(nonce + 4, CLIENT_NONCE);

    unsigned char *tag = out_devtype + len;
    int ret = mbedtls_chachapoly_encrypt_and_tag(&ctx, len, (uint8_t *)nonce, NULL, 0, devtype, out_devtype, tag);
    mbedtls_chachapoly_free(&ctx);
    return ret;
}

void hdkf_sha1_generate_encrypt_key(const unsigned char share_key[32], unsigned char srv_to_dev[32], unsigned char dev_to_srv[32])
{
    mbedtls_hkdf(&mbedtls_sha512_info, (const uint8_t *)Session_Encrypt_Salt, strlen(Session_Encrypt_Salt), share_key, 32,
                  (const uint8_t *)Session_S2D_Encryption_Info, strlen(Session_S2D_Encryption_Info), srv_to_dev, 32);

    mbedtls_hkdf(&mbedtls_sha512_info, (const uint8_t *)Session_Encrypt_Salt, strlen(Session_Encrypt_Salt), share_key, 32,
                  (const uint8_t *)Session_D2S_Encryption_Info, strlen(Session_D2S_Encryption_Info), dev_to_srv, 32);
}
