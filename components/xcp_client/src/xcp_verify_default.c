#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hal_log.h"

#include "cJSON.h"

#include "mbedtls/chachapoly.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/hkdf.h"
#include "mbedtls/md.h"
#include "mbedtls/platform_util.h"

#include "curve25519_dh.h"
#include "ed25519.h"

#include "xcp_client.h"
#include "xcp_mem.h"
#include "xcp_verify_default.h"

#define INIT_MESSAGE             \
    "{\"iq\":{\"id\":\"%u#1\",\"type\":\"query\",\"method\":\"urn:xiot:initialize\"," \
    "\"content\":{\"version\":\"1.0\",\"authentication\":\"device-type\"}}}"

#define VERIFY_START_MESSAGE     \
    "{\"iq\":{\"id\":\"%u#2\",\"type\":\"query\",\"method\":\"urn:xiot:verify-start\"," \
    "\"content\":{\"public-key\":\"%s\"}}}"

#define VERIFY_FINISH_MESSAGE    \
    "{\"iq\":{\"id\":\"%u#3\",\"type\":\"query\",\"method\":\"urn:xiot:verify-finish\"," \
    "\"content\":{\"device-id\":\"%s\",\"device-type\":\"%s\",\"signature\":\"%s\",\"codec\":1}}}"

#define INIT_METHOD              "urn:xiot:initialize"
#define VERIFY_START_METHOD      "urn:xiot:verify-start"
#define VERIFY_FINISH_METHOD     "urn:xiot:verify-finish"

#define PSK_HANDSHAKE_METHOD     "urn:xiot:handshake"

#define MESSAGE_TYPE_QUERY       "query"
#define MESSAGE_TYPE_RESULT      "result"

/* Request ids are "<timestamp>#<seq>"; a reply is accepted only when it
 * echoes the id of the request it answers, so stale, wrong or out-of-order
 * replies are rejected. */
#define INIT_SEQ                 1
#define VERIFY_START_SEQ         2
#define VERIFY_FINISH_SEQ        3
#define PSK_HANDSHAKE_SEQ        1

/* Fits "<timestamp>#<seq>" with a 10-digit timestamp plus the terminator */
#define MSG_ID_BUF_LEN           16

#define PSK_HANDSHAKE_MESSAGE    \
    "{\"iq\":{\"id\":\"%u#1\",\"type\":\"query\",\"method\":\"urn:xiot:handshake\"," \
    "\"content\":{\"device-id\":\"%s\",\"device-type\":\"%s\",\"product-id\":\"%s\"}}}"

#define SESSION_VERIFY_SALT      "Session-Verify-Encrypt-Salt"
#define SESSION_VERIFY_INFO      "Session-Verify-Encrypt-Info"
#define SESSION_ENCRYPT_SALT     "Session-Encryption-Salt"
#define SESSION_S2D_INFO         "Session-S2D-Encryption-Info"
#define SESSION_D2S_INFO         "Session-D2S-Encryption-Info"

#define SERVER_NONCE             "SV-Msg02"
#define CLIENT_NONCE             "SV-Msg03"

/* The protocol nonce is the 4 counter bytes followed by the message tag */
#define NONCE_PREFIX_LEN         4

static int _parse_message(const char *buf, int len, cJSON **root)
{
    if (buf == NULL || root == NULL || len <= 0) {
        hal_log_err("Message parse failed: invalid arguments!");
        return -1;
    }

    *root = cJSON_ParseWithLengthOpts(buf, len, NULL, 0);
    if (*root == NULL || !cJSON_IsObject(*root)) {
        hal_log_warn("Message parse failed");
        cJSON_Delete(*root);
        *root = NULL;
        return -1;
    }
    return 0;
}

static cJSON *_get_field(cJSON *parent, const char *name, cJSON_bool (*check)(const cJSON *))
{
    cJSON *field = cJSON_GetObjectItem(parent, name);
    if (field == NULL || !check(field)) {
        hal_log_warn("Field '%s' missing or type mismatch", name);
        return NULL;
    }
    return field;
}

static int _check_method(cJSON *iq, const char *expected)
{
    cJSON *method = _get_field(iq, "method", cJSON_IsString);
    if (method == NULL) {
        return -1;
    }
    const char *value = cJSON_GetStringValue(method);
    if (strcmp(value, expected) != 0) {
        hal_log_warn("Method(%s) does not match %s", value, expected);
        return -1;
    }
    return 0;
}

static int _check_type(cJSON *iq, const char *expected)
{
    cJSON *type = _get_field(iq, "type", cJSON_IsString);
    if (type == NULL) {
        return -1;
    }
    const char *value = cJSON_GetStringValue(type);
    if (strcmp(value, expected) != 0) {
        hal_log_warn("Type(%s) does not match %s", value, expected);
        return -1;
    }
    return 0;
}

static int _check_id(cJSON *iq, unsigned int timestamp, int seq)
{
    char expected_id[MSG_ID_BUF_LEN];
    int ret = snprintf(expected_id, sizeof(expected_id), "%u#%d", timestamp, seq);
    if (ret < 0 || (size_t)ret >= sizeof(expected_id)) {
        hal_log_err("Format expected message id failed, ret(%d)", ret);
        return -1;
    }

    cJSON *id = _get_field(iq, "id", cJSON_IsString);
    if (id == NULL) {
        return -1;
    }
    const char *value = cJSON_GetStringValue(id);
    if (strcmp(value, expected_id) != 0) {
        hal_log_warn("Id(%s) does not match %s", value, expected_id);
        return -1;
    }
    return 0;
}

int init_message_create(char *buf, int len, unsigned int timestamp)
{
    if (buf == NULL || len <= 0) {
        hal_log_err("Create init message failed: buf is NULL or len is invalid");
        return -1;
    }
    int ret = snprintf(buf, len, INIT_MESSAGE, timestamp);
    if (ret < 0 || ret >= len) {
        hal_log_warn("Create init message failed: truncated, ret(%d), len(%d)", ret, len);
        return -1;
    }
    return ret;
}

int verify_start_message_create(char *buf, int len, unsigned int timestamp, const char *public_key)
{
    if (buf == NULL || len <= 0 || public_key == NULL) {
        hal_log_err("Create verify-start message failed: invalid arguments");
        return -1;
    }
    int ret = snprintf(buf, len, VERIFY_START_MESSAGE, timestamp, public_key);
    if (ret < 0 || ret >= len) {
        hal_log_warn("Create verify-start message failed: truncated, ret(%d), len(%d)", ret, len);
        return -1;
    }
    return ret;
}

int verify_finish_message_create(char *buf, int len, unsigned int timestamp, const char *did, const char *dev_type,
                                 const char *signature_base64)
{
    if (buf == NULL || len <= 0 || did == NULL || dev_type == NULL || signature_base64 == NULL) {
        hal_log_err("Create verify-finish message failed: invalid arguments");
        return -1;
    }
    int ret = snprintf(buf, len, VERIFY_FINISH_MESSAGE, timestamp, did, dev_type, signature_base64);
    if (ret < 0 || ret >= len) {
        hal_log_warn("Create verify-finish message failed: truncated, ret(%d), len(%d)", ret, len);
        return -1;
    }
    return ret;
}

#if (XCP_CONNECT_MODE == XCP_TLS_PSK_MODE)
int xcp_tls_psk_handshake_message_create(char *buf, int len, unsigned int timestamp, const char *did,
                                         const char *dev_type, int product_id)
{
    if (buf == NULL || len <= 0 || did == NULL || dev_type == NULL) {
        hal_log_err("Create PSK handshake message failed: invalid arguments");
        return -1;
    }

    char product_id_str[11] = {0};
    int ret = snprintf(product_id_str, sizeof(product_id_str), "%d", product_id);
    if (ret < 0 || (size_t)ret >= sizeof(product_id_str)) {
        hal_log_warn("Product id(%d) formatted length(%d) is out of range", product_id, ret);
        return -1;
    }

    ret = snprintf(buf, len, PSK_HANDSHAKE_MESSAGE, timestamp, did, dev_type, product_id_str);
    if (ret < 0 || ret >= len) {
        hal_log_warn("Create PSK handshake message failed: truncated, ret(%d), len(%d)", ret, len);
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
int server_init_message_check(const char *buf, int len, unsigned int timestamp)
{
    cJSON *root = NULL;
    if (_parse_message(buf, len, &root) != 0) {
        return -1;
    }

    int ret = -1;
    cJSON *iq = _get_field(root, "iq", cJSON_IsObject);
    if ((iq != NULL) && (_check_method(iq, INIT_METHOD) == 0)
        && (_check_type(iq, MESSAGE_TYPE_RESULT) == 0)
        && (_check_id(iq, timestamp, INIT_SEQ) == 0)) {
        ret = 0;
    }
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
int server_verify_start_message_check(const char *buf, int len, unsigned int timestamp, char **server_pub_key,
                                      char **server_signature)
{
    if (server_pub_key == NULL || server_signature == NULL) {
        hal_log_err("Verify-start check failed: output parameter is NULL");
        return -1;
    }
    *server_pub_key = NULL;
    *server_signature = NULL;

    cJSON *root = NULL;
    if (_parse_message(buf, len, &root) != 0) {
        return -1;
    }

    int ret = -1;
    cJSON *iq = _get_field(root, "iq", cJSON_IsObject);
    cJSON *content = iq != NULL ? _get_field(iq, "content", cJSON_IsObject) : NULL;
    cJSON *public_key = content != NULL ? _get_field(content, "public-key", cJSON_IsString) : NULL;
    cJSON *signature = content != NULL ? _get_field(content, "signature", cJSON_IsString) : NULL;
    if (public_key == NULL || signature == NULL || _check_method(iq, VERIFY_START_METHOD) != 0
        || _check_type(iq, MESSAGE_TYPE_RESULT) != 0
        || _check_id(iq, timestamp, VERIFY_START_SEQ) != 0) {
        goto end;
    }

    char *pub_key_dup = xcp_mem_strdup(cJSON_GetStringValue(public_key));
    char *signature_dup = xcp_mem_strdup(cJSON_GetStringValue(signature));
    if (pub_key_dup == NULL || signature_dup == NULL) {
        hal_log_err("Verify-start check failed: no memory for output copy");
        xcp_mem_free(pub_key_dup);
        xcp_mem_free(signature_dup);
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
int server_verify_finish_check(const char *buf, int len, unsigned int timestamp)
{
    cJSON *root = NULL;
    if (_parse_message(buf, len, &root) != 0) {
        return -1;
    }

    int ret = -1;
    cJSON *iq = _get_field(root, "iq", cJSON_IsObject);
    if (iq != NULL && _check_method(iq, VERIFY_FINISH_METHOD) == 0
        && _check_type(iq, MESSAGE_TYPE_RESULT) == 0
        && _check_id(iq, timestamp, VERIFY_FINISH_SEQ) == 0) {
        ret = 0;
    }
    cJSON_Delete(root);
    return ret;
}

#if (XCP_CONNECT_MODE == XCP_TLS_PSK_MODE)
/*
{
    "iq": {
        "type": "result",
        "method": "urn:xiot:handshake",
        "id": "4001"
    }
}
*/
int xcp_tls_psk_handshake_verify_check(const char *buf, int len, unsigned int timestamp)
{
    cJSON *root = NULL;
    if (_parse_message(buf, len, &root) != 0) {
        return -1;
    }

    int ret = -1;
    cJSON *iq = _get_field(root, "iq", cJSON_IsObject);
    if (iq != NULL && _check_method(iq, PSK_HANDSHAKE_METHOD) == 0
        && _check_type(iq, MESSAGE_TYPE_RESULT) == 0
        && _check_id(iq, timestamp, PSK_HANDSHAKE_SEQ) == 0) {
        ret = 0;
    }
    cJSON_Delete(root);
    return ret;
}
#endif

int curve25519_create_key(unsigned char public_key[XCP_KEY_LEN], unsigned char secret_key[XCP_KEY_LEN])
{
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context ctr_drbg;

    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&ctr_drbg);

    int ret = mbedtls_ctr_drbg_seed(&ctr_drbg, mbedtls_entropy_func, &entropy, NULL, 0);
    if (ret != 0) {
        hal_log_err("Create session key pair failed: drbg seed error(-0x%04x)", -ret);
        goto fail;
    }

    ret = mbedtls_ctr_drbg_random(&ctr_drbg, secret_key, XCP_KEY_LEN);
    if (ret != 0) {
        hal_log_err("Create session key pair failed: drbg random error(-0x%04x)", -ret);
        goto fail;
    }

    mbedtls_ctr_drbg_free(&ctr_drbg);
    mbedtls_entropy_free(&entropy);
    curve25519_dh_CalculatePublicKey(public_key, secret_key);
    return 0;

fail:
    mbedtls_platform_zeroize(secret_key, XCP_KEY_LEN);
    mbedtls_platform_zeroize(public_key, XCP_KEY_LEN);
    mbedtls_ctr_drbg_free(&ctr_drbg);
    mbedtls_entropy_free(&entropy);
    return ret;
}

void curve25519_generate_shared_key(unsigned char secret_key[XCP_KEY_LEN],
                                    const unsigned char server_pub_key[XCP_KEY_LEN],
                                    unsigned char share_key[XCP_KEY_LEN])
{
    curve25519_dh_CreateSharedKey(share_key, server_pub_key, secret_key);
}

static int _hkdf_sha512(const char *salt, const char *info, const unsigned char ikm[XCP_KEY_LEN],
                        unsigned char okm[XCP_KEY_LEN])
{
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA512);
    if (md == NULL) {
        hal_log_err("Hkdf failed: SHA-512 unavailable");
        return -1;
    }

    int ret = mbedtls_hkdf(md, (const unsigned char *)salt, strlen(salt), ikm, XCP_KEY_LEN,
                           (const unsigned char *)info, strlen(info), okm, XCP_KEY_LEN);
    if (ret != 0) {
        hal_log_err("Hkdf failed: error(-0x%04x)", -ret);
        mbedtls_platform_zeroize(okm, XCP_KEY_LEN);
    }
    return ret;
}

int hkdf_sha512_generate_verify_key(const unsigned char share_key[XCP_KEY_LEN],
                                    unsigned char verify_key[XCP_KEY_LEN])
{
    return _hkdf_sha512(SESSION_VERIFY_SALT, SESSION_VERIFY_INFO, share_key, verify_key);
}

int hkdf_sha512_generate_encrypt_keys(const unsigned char share_key[XCP_KEY_LEN],
                                      unsigned char srv_to_dev[XCP_KEY_LEN],
                                      unsigned char dev_to_srv[XCP_KEY_LEN])
{
    int ret = _hkdf_sha512(SESSION_ENCRYPT_SALT, SESSION_S2D_INFO, share_key, srv_to_dev);
    if (ret != 0) {
        goto fail;
    }
    ret = _hkdf_sha512(SESSION_ENCRYPT_SALT, SESSION_D2S_INFO, share_key, dev_to_srv);
    if (ret != 0) {
        goto fail;
    }
    return 0;

fail:
    mbedtls_platform_zeroize(srv_to_dev, XCP_KEY_LEN);
    mbedtls_platform_zeroize(dev_to_srv, XCP_KEY_LEN);
    return ret;
}

static void _nonce_fill(unsigned char nonce[13], const char *tag)
{
    memset(nonce, 0, 13);
    strcpy((char *)nonce + NONCE_PREFIX_LEN, tag);
}

int chacha20Poly1305_decode_signature(unsigned char verify_key[XCP_KEY_LEN],
                                      const unsigned char signature[XCP_ENC_SIG_LEN],
                                      unsigned char out_sig[XCP_SIG_LEN])
{
    unsigned char nonce[13];
    _nonce_fill(nonce, SERVER_NONCE);

    const unsigned char *tag = signature + XCP_SIG_LEN;
    mbedtls_chachapoly_context ctx;
    mbedtls_chachapoly_init(&ctx);
    mbedtls_chachapoly_setkey(&ctx, verify_key);
    int ret = mbedtls_chachapoly_auth_decrypt(&ctx, XCP_SIG_LEN, nonce, NULL, 0, tag, signature, out_sig);
    mbedtls_chachapoly_free(&ctx);
    if (ret != 0) {
        hal_log_err("Decode signature failed: error(-0x%04x)", -ret);
    }
    return ret;
}

int chacha20Poly1305_encode_signature(unsigned char verify_key[XCP_KEY_LEN],
                                      const unsigned char signature[XCP_SIG_LEN],
                                      unsigned char out_sig[XCP_ENC_SIG_LEN])
{
    unsigned char nonce[13];
    _nonce_fill(nonce, CLIENT_NONCE);

    unsigned char *tag = out_sig + XCP_SIG_LEN;
    mbedtls_chachapoly_context ctx;
    mbedtls_chachapoly_init(&ctx);
    mbedtls_chachapoly_setkey(&ctx, verify_key);
    int ret = mbedtls_chachapoly_encrypt_and_tag(&ctx, XCP_SIG_LEN, nonce, NULL, 0, signature, out_sig, tag);
    mbedtls_chachapoly_free(&ctx);
    if (ret != 0) {
        hal_log_err("Encode signature failed: error(-0x%04x)", -ret);
    }
    return ret;
}

int chacha20Poly1305_encode_field(unsigned char verify_key[XCP_KEY_LEN], const unsigned char *field, int len,
                                  unsigned char *out)
{
    if (field == NULL || out == NULL || len < 0) {
        hal_log_err("Encode field failed: invalid arguments, len(%d)", len);
        return -1;
    }

    unsigned char nonce[13];
    _nonce_fill(nonce, CLIENT_NONCE);

    unsigned char *tag = out + len;
    mbedtls_chachapoly_context ctx;
    mbedtls_chachapoly_init(&ctx);
    mbedtls_chachapoly_setkey(&ctx, verify_key);
    int ret = mbedtls_chachapoly_encrypt_and_tag(&ctx, len, nonce, NULL, 0, field, out, tag);
    mbedtls_chachapoly_free(&ctx);
    if (ret != 0) {
        hal_log_err("Encode field failed: error(-0x%04x)", -ret);
    }
    return ret;
}

int ed25519_verify_signature(const unsigned char our_pk[XCP_KEY_LEN], const unsigned char srv_pk[XCP_KEY_LEN],
                             const unsigned char srvLTPK[XCP_KEY_LEN], const unsigned char signature[XCP_SIG_LEN])
{
    unsigned char session[XCP_KEY_LEN * 2];
    memcpy(session, our_pk, XCP_KEY_LEN);
    memcpy(session + XCP_KEY_LEN, srv_pk, XCP_KEY_LEN);
    return ed25519_verify(signature, session, XCP_KEY_LEN * 2, srvLTPK);
}

void ed25519_generate_signature(const unsigned char our_pk[XCP_KEY_LEN], const unsigned char srv_pk[XCP_KEY_LEN],
                                const unsigned char devLTPK[XCP_KEY_LEN], const unsigned char devLTSK[XCP_KEY_LEN],
                                unsigned char signature[XCP_SIG_LEN])
{
    unsigned char session[XCP_KEY_LEN * 2];
    memcpy(session, our_pk, XCP_KEY_LEN);
    memcpy(session + XCP_KEY_LEN, srv_pk, XCP_KEY_LEN);
    ed25519_sign(signature, session, XCP_KEY_LEN * 2, devLTPK, devLTSK);
}
