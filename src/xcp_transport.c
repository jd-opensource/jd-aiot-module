#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "hal_log.h"
#include "mbedtls/base64.h"
#include "mbedtls/chachapoly.h"

#include "xcp_client.h"
#include "xcp_mem.h"
#include "xcp_transport.h"
#include "xcp_verify_default.h"
#include "xcp_ws.h"

#define XCP_MAX_PACKET_LEN          4096
#define XCP_MAC_LEN                 16
#define XCP_KEY_LEN                 32
#define XCP_NONCE_LEN               12
#define XCP_NONCE_CTR_OFFSET        4
#define XCP_SIGNATURE_LEN           64
#define XCP_SIGNATURE_BUF_LEN       80
#define XCP_BASE64_KEY_BUF_LEN      64
#define XCP_BASE64_FIELD_LEN        128

/**
 * @brief  XCP transport context
 *
 *         Holds the websocket handle and the session state of the compiled
 *         connection mode. In key-pair mode the ChaCha20-Poly1305 contexts
 *         and the packet counters form the secure channel established by
 *         the verify handshake.
 */
typedef struct {
    void        *ws;               /*!< WebSocket handle, NULL while disconnected */
    char        *did;              /*!< Heap copy of the device id */
    char        *dev_type;         /*!< Heap copy of the device type URN */
    const char  *dev_cert;         /*!< Device certificate PEM, borrowed from dev_info */
    const char  *dev_key;          /*!< Device private key PEM, borrowed from dev_info */
#if (XCP_CONNECT_MODE == XCP_KEY_PAIR_MODE)
    unsigned char              cli_pk[XCP_KEY_LEN];              /*!< Device long-term public key */
    unsigned char              cli_sk[XCP_KEY_LEN];              /*!< Device long-term secret key */
    unsigned char              srv_pk[XCP_KEY_LEN];              /*!< Server long-term public key */
    uint32_t                   send_cnt;                         /*!< Sent packet counter, feeds the nonce */
    uint32_t                   recv_cnt;                         /*!< Received packet counter, feeds the nonce */
    mbedtls_chachapoly_context send_ctx;                         /*!< Client-to-server session cipher */
    mbedtls_chachapoly_context recv_ctx;                         /*!< Server-to-client session cipher */
    unsigned char              send_buf[XCP_MAX_PACKET_LEN];     /*!< Encrypt-then-MAC staging buffer */
    unsigned char              recv_buf[XCP_MAX_PACKET_LEN];     /*!< Receive staging buffer */
#endif
#if (XCP_CONNECT_MODE == XCP_TLS_PSK_MODE)
    const char  *psk;              /*!< Pre-shared key, borrowed from dev_info */
    const char  *psk_id;           /*!< PSK identity, borrowed from dev_info */
    int          product_id;       /*!< Product id of the handshake message */
#endif
} xcp_ctx_t;

#if (XCP_CONNECT_MODE == XCP_TLS_PSK_MODE)

static int _psk_handshake(xcp_ctx_t *ctx, uint32_t timeout_ms)
{
    uint8_t data_buf[1024] = {0};
    unsigned int handshake_ts = time(NULL);

    int len = xcp_tls_psk_handshake_message_create((char *)data_buf, sizeof(data_buf), handshake_ts, ctx->did,
                                                   ctx->dev_type, ctx->product_id);
    if (len < 0 || (size_t)len >= sizeof(data_buf)) {
        hal_log_err("Create handshake message failed, len(%d)", len);
        return -1;
    }

    int ret = xcp_ws_write_text(ctx->ws, data_buf, len, timeout_ms);
    if (ret != 0) {
        hal_log_err("Send handshake message failed, ret(%d)", ret);
        return -1;
    }
    data_buf[len] = 0;
    hal_log_debug("Send handshake message(%d): %s", len, (char *)data_buf);

    memset(data_buf, 0, sizeof(data_buf));
    ret = xcp_ws_read(ctx->ws, data_buf, sizeof(data_buf) - 1, timeout_ms);
    if (ret <= 0 || (size_t)ret >= sizeof(data_buf)) {
        hal_log_err("Receive handshake result failed, ret(%d)", ret);
        return -1;
    }
    data_buf[ret] = 0;
    hal_log_debug("Receive handshake result(%d): %s", ret, (char *)data_buf);

    ret = xcp_tls_psk_handshake_verify_check((char *)data_buf, ret, handshake_ts);
    if (ret != 0) {
        hal_log_err("Handshake result check failed, ret(%d)", ret);
        return ret;
    }
    return 0;
}

#endif

#if (XCP_CONNECT_MODE == XCP_KEY_PAIR_MODE)

static int _ws_write_msg(xcp_ctx_t *ctx, const char *msg, int len, uint32_t timeout_ms)
{
    int ret = xcp_ws_write_text(ctx->ws, (const uint8_t *)msg, len, timeout_ms);
    if (ret != 0) {
        hal_log_err("Send message failed, ret(%d)", ret);
        return -1;
    }
    return 0;
}

static int _ws_read_msg(xcp_ctx_t *ctx, uint32_t timeout_ms)
{
    int ret = xcp_ws_read(ctx->ws, ctx->recv_buf, sizeof(ctx->recv_buf) - 1, timeout_ms);
    if (ret <= 0) {
        hal_log_err("Receive message failed, ret(%d)", ret);
        return -1;
    }
    ctx->recv_buf[ret] = 0;
    hal_log_debug("Receive message(%d): %s", ret, (char *)ctx->recv_buf);
    return ret;
}

static int _decode_base64_fixed(unsigned char *out, size_t out_len, const char *in, const char *what)
{
    size_t olen = 0;
    int ret = mbedtls_base64_decode(out, out_len, &olen, (const uint8_t *)in, strlen(in));
    if (ret != 0 || olen != out_len) {
        hal_log_err("Decode %s failed, ret(%d), len(%u)", what, ret, (unsigned int)olen);
        return -1;
    }
    return 0;
}

static int _encode_field(const unsigned char *in, size_t in_len, char *out, size_t out_size, const char *what)
{
    size_t olen = 0;
    int ret = mbedtls_base64_encode((unsigned char *)out, out_size - 1, &olen, in, in_len);
    if (ret != 0 || olen >= out_size - 1) {
        hal_log_err("Encode %s failed, ret(%d), len(%u)", what, ret, (unsigned int)olen);
        return -1;
    }
    out[olen] = 0;
    return 0;
}

static void _nonce_from_cnt(uint32_t cnt, unsigned char nonce[XCP_NONCE_LEN])
{
    memset(nonce, 0, XCP_NONCE_LEN);
    nonce[XCP_NONCE_CTR_OFFSET + 0] = (unsigned char)(cnt & 0xff);
    nonce[XCP_NONCE_CTR_OFFSET + 1] = (unsigned char)((cnt >> 8) & 0xff);
    nonce[XCP_NONCE_CTR_OFFSET + 2] = (unsigned char)((cnt >> 16) & 0xff);
    nonce[XCP_NONCE_CTR_OFFSET + 3] = (unsigned char)((cnt >> 24) & 0xff);
}

static int _encrypt_field(unsigned char *key, const unsigned char *in, int len, unsigned char *out)
{
    int ret = chacha20Poly1305_encode_field(key, in, len, out);
    if (ret != 0) {
        hal_log_err("Encrypt field failed, ret(%d)", ret);
    }
    return ret;
}

static int _verify_exchange(xcp_ctx_t *ctx, uint32_t timeout_ms)
{
    unsigned char session_cli_pk[XCP_KEY_LEN];
    unsigned char session_cli_sk[XCP_KEY_LEN];
    unsigned char session_srv_pk[XCP_KEY_LEN];
    unsigned char session_share_key[XCP_KEY_LEN];
    unsigned char session_verify_key[XCP_KEY_LEN];
    unsigned char signature[XCP_SIGNATURE_BUF_LEN];
    unsigned char dec_signature[XCP_SIGNATURE_LEN];
    char key_buf[XCP_BASE64_KEY_BUF_LEN];
    char signature_base64[XCP_BASE64_FIELD_LEN];
    char did_buf[XCP_BASE64_FIELD_LEN];
    char dev_type_buf[XCP_BASE64_FIELD_LEN];
    int ret;

    unsigned int init_ts = time(NULL);
    int len = init_message_create((char *)ctx->send_buf, sizeof(ctx->send_buf), init_ts);
    if (len < 0) {
        hal_log_err("Create init message failed");
        return -1;
    }
    hal_log_debug("Send init message(%d): %s", len, (char *)ctx->send_buf);
    ret = _ws_write_msg(ctx, (const char *)ctx->send_buf, len, timeout_ms);
    if (ret != 0) {
        return ret;
    }

    ret = _ws_read_msg(ctx, timeout_ms);
    if (ret < 0) {
        return ret;
    }
    ret = server_init_message_check((const char *)ctx->recv_buf, ret, init_ts);
    if (ret != 0) {
        hal_log_err("Server init message check failed, ret(%d)", ret);
        return ret;
    }

    ret = curve25519_create_key(session_cli_pk, session_cli_sk);
    if (ret != 0) {
        hal_log_err("Create session key pair failed, ret(%d)", ret);
        return ret;
    }

    ret = _encode_field(session_cli_pk, sizeof(session_cli_pk), key_buf, sizeof(key_buf), "session public key");
    if (ret != 0) {
        return ret;
    }
    unsigned int verify_start_ts = time(NULL);
    len = verify_start_message_create((char *)ctx->send_buf, sizeof(ctx->send_buf), verify_start_ts, key_buf);
    if (len < 0) {
        hal_log_err("Create verify-start message failed");
        return -1;
    }
    hal_log_debug("Send verify-start message(%d): %s", len, (char *)ctx->send_buf);
    ret = _ws_write_msg(ctx, (const char *)ctx->send_buf, len, timeout_ms);
    if (ret != 0) {
        return ret;
    }

    ret = _ws_read_msg(ctx, timeout_ms);
    if (ret < 0) {
        return ret;
    }
    char *server_public_key = NULL;
    char *server_signature = NULL;
    ret = server_verify_start_message_check((const char *)ctx->recv_buf, ret, verify_start_ts, &server_public_key,
                                            &server_signature);
    if (ret != 0) {
        hal_log_err("Server verify-start message check failed, ret(%d)", ret);
        return ret;
    }

    ret = _decode_base64_fixed(session_srv_pk, sizeof(session_srv_pk), server_public_key, "server public key");
    xcp_mem_free(server_public_key);
    if (ret != 0) {
        xcp_mem_free(server_signature);
        return ret;
    }
    ret = _decode_base64_fixed(signature, sizeof(signature), server_signature, "server signature");
    xcp_mem_free(server_signature);
    if (ret != 0) {
        return ret;
    }

    curve25519_generate_shared_key(session_cli_sk, session_srv_pk, session_share_key);
    ret = hkdf_sha512_generate_verify_key(session_share_key, session_verify_key);
    if (ret != 0) {
        hal_log_err("Derive session verify key failed, ret(-0x%04x)", -ret);
        return ret;
    }

    ret = chacha20Poly1305_decode_signature(session_verify_key, signature, dec_signature);
    if (ret != 0) {
        hal_log_err("Decode server signature failed, ret(%d)", ret);
        return ret;
    }

    if (!ed25519_verify_signature(session_cli_pk, session_srv_pk, ctx->srv_pk, dec_signature)) {
        hal_log_err("Verify server signature failed");
        return -1;
    }

    ed25519_generate_signature(session_cli_pk, session_srv_pk, ctx->cli_pk, ctx->cli_sk, dec_signature);
    ret = chacha20Poly1305_encode_signature(session_verify_key, dec_signature, signature);
    if (ret != 0) {
        hal_log_err("Encode device signature failed, ret(%d)", ret);
        return ret;
    }

    ret = _encode_field(signature, sizeof(signature), signature_base64, sizeof(signature_base64), "signature");
    if (ret != 0) {
        return ret;
    }

    int did_len = strlen(ctx->did);
    if (did_len <= 0 || (size_t)did_len > sizeof(ctx->recv_buf) - XCP_MAC_LEN) {
        hal_log_err("Did length(%d) is out of range", did_len);
        return -1;
    }
    ret = _encrypt_field(session_verify_key, (const unsigned char *)ctx->did, did_len, ctx->recv_buf);
    if (ret != 0) {
        return ret;
    }
    ret = _encode_field(ctx->recv_buf, did_len + XCP_MAC_LEN, did_buf, sizeof(did_buf), "did");
    if (ret != 0) {
        return ret;
    }

    int dev_type_len = strlen(ctx->dev_type);
    if (dev_type_len <= 0 || (size_t)dev_type_len > sizeof(ctx->recv_buf) - XCP_MAC_LEN) {
        hal_log_err("Dev type length(%d) is out of range", dev_type_len);
        return -1;
    }
    ret = _encrypt_field(session_verify_key, (const unsigned char *)ctx->dev_type, dev_type_len, ctx->recv_buf);
    if (ret != 0) {
        return ret;
    }
    ret = _encode_field(ctx->recv_buf, dev_type_len + XCP_MAC_LEN, dev_type_buf, sizeof(dev_type_buf), "dev type");
    if (ret != 0) {
        return ret;
    }

    unsigned int verify_finish_ts = time(NULL);
    len = verify_finish_message_create((char *)ctx->send_buf, sizeof(ctx->send_buf), verify_finish_ts, did_buf,
                                       dev_type_buf, signature_base64);
    if (len < 0) {
        hal_log_err("Create verify-finish message failed");
        return -1;
    }
    hal_log_debug("Send verify-finish message(%d): %s", len, (char *)ctx->send_buf);
    ret = _ws_write_msg(ctx, (const char *)ctx->send_buf, len, timeout_ms);
    if (ret != 0) {
        return ret;
    }

    unsigned char session_srv_to_cli_key[XCP_KEY_LEN];
    unsigned char session_cli_to_srv_key[XCP_KEY_LEN];
    ret = hkdf_sha512_generate_encrypt_keys(session_share_key, session_srv_to_cli_key, session_cli_to_srv_key);
    if (ret != 0) {
        hal_log_err("Derive session encrypt keys failed, ret(-0x%04x)", -ret);
        return ret;
    }

    mbedtls_chachapoly_setkey(&ctx->send_ctx, session_cli_to_srv_key);
    mbedtls_chachapoly_setkey(&ctx->recv_ctx, session_srv_to_cli_key);
    ctx->send_cnt = 0;
    ctx->recv_cnt = 0;

    unsigned char buf[256];
    ret = xcp_read(ctx, buf, sizeof(buf), timeout_ms);
    if (ret <= 0) {
        hal_log_err("Receive server verify-finish result failed, ret(%d)", ret);
        return ret;
    }
    buf[ret] = 0;
    hal_log_debug("Receive server verify-finish result(%d): %s", ret, (char *)buf);
    ret = server_verify_finish_check((const char *)buf, ret, verify_finish_ts);
    if (ret != 0) {
        hal_log_err("Server verify-finish check failed, ret(%d)", ret);
        return -1;
    }
    hal_log_debug("Verify handshake ok, XCP connected");

    return 0;
}

#endif

void xcp_free(void *p)
{
    xcp_ctx_t *ctx = (xcp_ctx_t *)p;
    if (ctx == NULL) {
        return;
    }

    xcp_disconnect(ctx);
    xcp_mem_free(ctx->dev_type);
    xcp_mem_free(ctx->did);
#if (XCP_CONNECT_MODE == XCP_KEY_PAIR_MODE)
    mbedtls_chachapoly_free(&ctx->send_ctx);
    mbedtls_chachapoly_free(&ctx->recv_ctx);
#endif
    xcp_mem_free(ctx);
}

void *xcp_new(const dev_info_t *dev_info)
{
    if (dev_info == NULL || dev_info->did == NULL || dev_info->dev_type == NULL) {
        hal_log_err("Create transport failed: dev_info, did or dev_type is NULL");
        return NULL;
    }
#if (XCP_CONNECT_MODE == XCP_KEY_PAIR_MODE)
    if (dev_info->DeviceLTPK == NULL || dev_info->DeviceLTSK == NULL || dev_info->ServerLTPK == NULL) {
        hal_log_err("Create transport failed: long-term key is NULL");
        return NULL;
    }
#elif (XCP_CONNECT_MODE == XCP_TLS_CRT_MODE)
    if (dev_info->dev_cert == NULL || dev_info->dev_prvi_key == NULL) {
        hal_log_err("Create transport failed: dev_cert or dev_prvi_key is NULL");
        return NULL;
    }
#elif (XCP_CONNECT_MODE == XCP_TLS_PSK_MODE)
    if (dev_info->psk == NULL || dev_info->psk_id == NULL) {
        hal_log_err("Create transport failed: psk or psk_id is NULL");
        return NULL;
    }
#endif

    xcp_ctx_t *ctx = (xcp_ctx_t *)xcp_mem_calloc(1, sizeof(xcp_ctx_t));
    if (ctx == NULL) {
        hal_log_err("Create transport failed: no memory for ctx");
        return NULL;
    }

    ctx->did = xcp_mem_strdup(dev_info->did);
    ctx->dev_type = xcp_mem_strdup(dev_info->dev_type);
    if (ctx->did == NULL || ctx->dev_type == NULL) {
        hal_log_err("Create transport failed: no memory for did or dev_type");
        goto new_fail;
    }

    ctx->dev_cert = dev_info->dev_cert;
    ctx->dev_key = dev_info->dev_prvi_key;

#if (XCP_CONNECT_MODE == XCP_KEY_PAIR_MODE)
    if (_decode_base64_fixed(ctx->cli_pk, sizeof(ctx->cli_pk), dev_info->DeviceLTPK, "device public key") != 0 ||
        _decode_base64_fixed(ctx->cli_sk, sizeof(ctx->cli_sk), dev_info->DeviceLTSK, "device secret key") != 0 ||
        _decode_base64_fixed(ctx->srv_pk, sizeof(ctx->srv_pk), dev_info->ServerLTPK, "server public key") != 0) {
        goto new_fail;
    }
    mbedtls_chachapoly_init(&ctx->send_ctx);
    mbedtls_chachapoly_init(&ctx->recv_ctx);
#elif (XCP_CONNECT_MODE == XCP_TLS_PSK_MODE)
    ctx->psk = dev_info->psk;
    ctx->psk_id = dev_info->psk_id;
    ctx->product_id = dev_info->product_id;
#endif

    return ctx;

new_fail:
    xcp_mem_free(ctx->dev_type);
    xcp_mem_free(ctx->did);
    xcp_mem_free(ctx);
    return NULL;
}

#if (XCP_CONNECT_MODE == XCP_TLS_PSK_MODE) || (XCP_CONNECT_MODE == XCP_TLS_CRT_MODE)

static void _tls_param_fill(xcp_ctx_t *ctx, xcp_ws_tls_param_t *tls_param)
{
    memset(tls_param, 0, sizeof(*tls_param));
#if (XCP_CONNECT_MODE == XCP_TLS_PSK_MODE)
    tls_param->psk = ctx->psk;
    tls_param->psk_len = strlen(ctx->psk);
    tls_param->psk_id = ctx->psk_id;
    tls_param->psk_id_len = strlen(ctx->psk_id);
#else
    tls_param->ca_crt = XCP_CA_CRT_PEM;
    tls_param->ca_crt_len = strlen(XCP_CA_CRT_PEM) + 1;
    tls_param->dev_crt = ctx->dev_cert;
    tls_param->dev_crt_len = strlen(ctx->dev_cert) + 1;
    tls_param->private_key = ctx->dev_key;
    tls_param->private_key_len = strlen(ctx->dev_key) + 1;
#endif
}

#endif

int xcp_connect(void *p, const char *url, int opt_port, uint32_t timeout_ms)
{
    xcp_ctx_t *ctx = (xcp_ctx_t *)p;
    if (ctx == NULL || url == NULL) {
        hal_log_err("Connect failed: ctx or url is NULL");
        return -1;
    }
    if (ctx->ws != NULL) {
        hal_log_err("Connect failed: transport is already connected");
        return -1;
    }

#if (XCP_CONNECT_MODE == XCP_KEY_PAIR_MODE)
    void *ws = xcp_ws_connect(url, opt_port, NULL, timeout_ms);
#else
    xcp_ws_tls_param_t tls_param;
    _tls_param_fill(ctx, &tls_param);
    void *ws = xcp_ws_connect(url, opt_port, &tls_param, timeout_ms);
#endif
    if (ws == NULL) {
        hal_log_err("Connect failed: websocket connect failed");
        return -1;
    }
    ctx->ws = ws;

#if (XCP_CONNECT_MODE == XCP_KEY_PAIR_MODE)
    if (_verify_exchange(ctx, timeout_ms) != 0) {
        hal_log_err("Connect failed: verify handshake failed");
        xcp_disconnect(ctx);
        return -1;
    }
#elif (XCP_CONNECT_MODE == XCP_TLS_PSK_MODE)
    if (_psk_handshake(ctx, timeout_ms) != 0) {
        hal_log_err("Connect failed: PSK handshake failed");
        xcp_disconnect(ctx);
        return -1;
    }
#endif
    return 0;
}

void xcp_disconnect(void *p)
{
    xcp_ctx_t *ctx = (xcp_ctx_t *)p;
    if (ctx == NULL) {
        return;
    }
    if (ctx->ws != NULL) {
        xcp_ws_disconnect(ctx->ws);
        ctx->ws = NULL;
    }
}

int xcp_write(void *p, const unsigned char *buf, int len, uint32_t timeout_ms)
{
    xcp_ctx_t *ctx = (xcp_ctx_t *)p;
    if (ctx == NULL || ctx->ws == NULL || (buf == NULL && len != 0) || len < 0 || len > XCP_MAX_PAYLOAD_LEN) {
        hal_log_err("Write failed: invalid arguments, len(%d)", len);
        return -1;
    }

#if (XCP_CONNECT_MODE == XCP_KEY_PAIR_MODE)
    unsigned char nonce[XCP_NONCE_LEN];
    _nonce_from_cnt(ctx->send_cnt++, nonce);

    unsigned char *tag = ctx->send_buf + len;
    int ret = mbedtls_chachapoly_encrypt_and_tag(&ctx->send_ctx, len, nonce, NULL, 0, buf, ctx->send_buf, tag);
    if (ret != 0) {
        hal_log_err("Write failed: encrypt failed, ret(%d)", ret);
        return -1;
    }
    return xcp_ws_write(ctx->ws, ctx->send_buf, len + XCP_MAC_LEN, timeout_ms) == 0 ? 0 : -1;
#else
    return xcp_ws_write_text(ctx->ws, buf, len, timeout_ms) == 0 ? 0 : -1;
#endif
}

int xcp_read(void *p, unsigned char *buf, int len, uint32_t timeout_ms)
{
    xcp_ctx_t *ctx = (xcp_ctx_t *)p;
    if (ctx == NULL || ctx->ws == NULL || (buf == NULL && len != 0) || len < 0) {
        hal_log_err("Read failed: invalid arguments, len(%d)", len);
        return -1;
    }

#if (XCP_CONNECT_MODE == XCP_KEY_PAIR_MODE)
    int ret = xcp_ws_read(ctx->ws, ctx->recv_buf, sizeof(ctx->recv_buf), timeout_ms);
    if (ret <= 0) {
        return ret;
    }
    if (ret <= XCP_MAC_LEN) {
        hal_log_err("Read failed: frame too short, len(%d)", ret);
        return -1;
    }

    int data_len = ret - XCP_MAC_LEN;
    if (data_len > len) {
        hal_log_err("Read failed: buffer too small, need(%d), capacity(%d)", data_len, len);
        return -1;
    }

    unsigned char nonce[XCP_NONCE_LEN];
    _nonce_from_cnt(ctx->recv_cnt++, nonce);

    unsigned char *tag = ctx->recv_buf + data_len;
    ret = mbedtls_chachapoly_auth_decrypt(&ctx->recv_ctx, data_len, nonce, NULL, 0, tag, ctx->recv_buf, buf);
    if (ret != 0) {
        hal_log_err("Read failed: decrypt failed, ret(%d)", ret);
        return ret;
    }
    return data_len;
#else
    return xcp_ws_read(ctx->ws, buf, len, timeout_ms);
#endif
}
