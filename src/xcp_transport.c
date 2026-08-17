#include "xcp_transport.h"
#include "hal_websocket.h"
#include "hal_log.h"
#include "mbedtls/base64.h"
#include "mbedtls/chachapoly.h"
#include "xcp_verify_default.h"
#include <assert.h>
#include <time.h>
#include <string.h>
#include <stdlib.h>

#include "xcp_client.h"

#define XCP_MAX_PACKET_LEN      4096
#define XCP_MAC_LEN             16
#define XCP_APP_DATA_LEN        (XCP_MAX_PACKET_LEN - XCP_MAC_LEN)
#define XCP_RECV_MIN_LEN        XCP_MAC_LEN

typedef struct {
    void *ws;
    char *did;
    char *dev_type;
    const char *dev_cert;
    const char *dev_key;
#if(XCP_CONNECT_MODE == XCP_KEY_PAIR_MODE)	
    unsigned char cli_pk[32];
    unsigned char cli_sk[32];
    unsigned char srv_pk[32];
    uint32_t send_cnt;
    uint32_t recv_cnt;
    mbedtls_chachapoly_context send_ctx;
    mbedtls_chachapoly_context recv_ctx;
    unsigned char send_buf[XCP_MAX_PACKET_LEN];
    unsigned char recv_buf[XCP_MAX_PACKET_LEN];
#endif	
} xcp_ctx_t;

#if(XCP_CONNECT_MODE == XCP_TLS_PSK_MODE)
static int _xcp_tls_psk_handshake(xcp_ctx_t *ctx, uint32_t timeout_ms)
{
	uint8_t data_buf[1024] = {0};
    int len = xcp_tls_psk_handshake_message_create((char *)data_buf, sizeof(data_buf), time(NULL), get_did(), DEV_TYPE, DEV_PRODUCT_ID);
    if (len < 0 || (size_t)len >= sizeof(data_buf)) {
        hal_log_err("create xcp_tls_psk_handshake message failed, len*%d", len);
        return -1;
    }
    int ret = hal_ws_write_text(ctx->ws, data_buf, len, timeout_ms);
    if (ret != 0) {
        hal_log_err("send init message fail!");
        return -1;
    }
	data_buf[len] = 0;
    hal_log_debug("\r\nsend xcp_tls_psk_handshake message(%d):\n%s", len, (char *)data_buf);
	
	memset(data_buf,0,sizeof(data_buf));
    ret = hal_ws_read(ctx->ws, data_buf, sizeof(data_buf) - 1, timeout_ms);
    if (ret <= 0 || (size_t)ret >= sizeof(data_buf)) {
        // hal_log_err("recv xcp_tls_psk_handshake message timeout");
        hal_log_err("recv xcp_tls_psk_handshake message failed, ret(%d)", ret);
        return -1;
    }
    data_buf[ret] = 0;
    hal_log_debug("\r\nrecv xcp_tls_psk_handshake message(%d):\n%s", ret, data_buf);
    ret = xcp_tls_psk_handshake_verify_check((char *)data_buf, ret);
    if (ret != 0) {
        hal_log_err("xcp_tls_psk_handshake_verify_check fail, ret(%d)", ret);
        return ret;
    }
    return 0;
}
#endif

#if(XCP_CONNECT_MODE == XCP_KEY_PAIR_MODE)	
static int _xcp_verify(xcp_ctx_t *ctx, uint32_t timeout_ms)
{
    int len = init_message_create((char *)ctx->send_buf, sizeof(ctx->send_buf), time(NULL));
    if (len < 0) {
        hal_log_err("create init message failed");
        return -1;
    }
    hal_log_debug("send init message(%d):\n%s", len, ctx->send_buf);
    int ret = hal_ws_write_text(ctx->ws, ctx->send_buf, len, timeout_ms);
    if (ret != 0) {
        hal_log_err("send init message fail!");
        return -1;
    }

    ret = hal_ws_read(ctx->ws, ctx->recv_buf, sizeof(ctx->recv_buf), timeout_ms);
    if (ret <= 0) {
        hal_log_err("recv server init message timeout");
        return -1;
    }
    ctx->recv_buf[ret] = 0;
    hal_log_debug("recv server init message(%d):\n%s", ret, ctx->recv_buf);
    ret = server_init_message_check((char *)ctx->recv_buf, ret);
    if (ret != 0) {
        hal_log_err("server_init_message_check fail, ret(%d)", ret);
        return ret;
    }

    unsigned char session_cli_pk[32], session_cli_sk[32];
    hal_log_debug("server_init_message_check ok, send verify-start message");
    ret = curve25519_create_key(session_cli_pk, session_cli_sk);
    if (ret != 0) {
        hal_log_err("curve25519_create_key fail, ret(%d)", ret);
        return ret;
    }
    //hal_log_debug("generate curve25519 pair key:");
    //hal_log_hex_debug(session_cli_pk, sizeof(session_cli_pk));
    //hal_log_hex_debug(session_cli_sk, sizeof(session_cli_sk));

    unsigned char key_buf[64];
    size_t olen;
    mbedtls_base64_encode(key_buf, sizeof(key_buf), &olen, session_cli_pk, sizeof(session_cli_pk));
    key_buf[olen] = 0;
    //hal_log_debug("public key(%d): %s", olen, key_buf);
    len = verify_start_message_create((char *)ctx->send_buf, sizeof(ctx->send_buf), time(NULL), (char *)key_buf);
    if (len < 0) {
        hal_log_err("create verify-start message failed");
        return -1;
    }
    hal_log_debug("send verify-start message(%d):\n%s", len, ctx->send_buf);
    ret = hal_ws_write_text(ctx->ws, ctx->send_buf, len, timeout_ms);
    if (ret != 0) {
        hal_log_err("verify-start message send fail, ret(%d)", ret);
        return ret;
    }

    ret = hal_ws_read(ctx->ws, ctx->recv_buf, sizeof(ctx->recv_buf), timeout_ms);
    if (ret <= 0) {
        hal_log_err("recv server verify-start message fail, ret(%d)", ret);
        return ret;
    }
    ctx->recv_buf[ret] = 0;
    hal_log_debug("recv server verify-start message(%d):\n%s", ret, ctx->recv_buf);
    char *server_public_key = NULL;
    char *server_signature = NULL;
    ret = server_verify_start_message_check((char *)ctx->recv_buf, ret, &server_public_key, &server_signature);
    if (ret != 0) {
        hal_log_err("server_verify_start_message_check fail, ret(%d)", ret);
        return ret;
    }
    //hal_log_debug("server_verify_start_message_check success!\nserver_public_key: %s\nserver_signature:%s", server_public_key, server_signature);
    unsigned char session_srv_pk[32];
    ret = mbedtls_base64_decode(session_srv_pk, sizeof(session_srv_pk), &olen, (uint8_t *)server_public_key, strlen(server_public_key));
    free(server_public_key);
    if (ret != 0 || olen != sizeof(session_srv_pk)) {
        hal_log_err("server public key error, ret(%d), len(%d)", ret, olen);
        free(server_signature);
        return -1;
    }
    unsigned char signature[80];
    ret = mbedtls_base64_decode(signature, sizeof(signature), &olen, (uint8_t *)server_signature, strlen(server_signature));
    free(server_signature);
    if (ret != 0 || olen != sizeof(signature)) {
        hal_log_err("server signature error, ret(%d), len(%d)", ret, olen);
        return -1;
    }

    unsigned char session_share_key[32], session_verify_key[32];
    curve25519_generate_shared_key(session_cli_sk, session_srv_pk, session_share_key);
    hdkf_sha1_generate_verfiky(session_share_key, session_verify_key);

    //hal_log_debug("session server_public_key, share_key, verify_key");
    //hal_log_hex_debug(session_srv_pk, sizeof(session_srv_pk));
    //hal_log_hex_debug(session_share_key, sizeof(session_share_key));
    //hal_log_hex_debug(session_verify_key, sizeof(session_verify_key));

    unsigned char dec_signature[64];
    ret = chacha20Poly1305_decode_signature(session_verify_key, signature, dec_signature);
    if (ret != 0) {
        hal_log_err("decode server signature failed, ret(%d)", ret);
        return ret;
    }
    //hal_log_debug("server signature & dec_signature, ret(%d)", ret);
    //hal_log_hex_debug(signature, sizeof(signature));
    //hal_log_hex_debug(dec_signature, sizeof(dec_signature));

    ret = ed25519_verify_signature(session_cli_pk, session_srv_pk, ctx->srv_pk, dec_signature);
    if (!ret) {
        hal_log_err("ed25519_verify_signature fail (%d)", ret);
        return -1;
    }
    hal_log_debug("ed25519_verify_signature success, start verify-finish step");
    ed25519_generate_signature(session_cli_pk, session_srv_pk, ctx->cli_pk, ctx->cli_sk, dec_signature);
    chacha20Poly1305_encode_signature(session_verify_key, dec_signature, signature);

    unsigned char signature_base64[128];
    ret = mbedtls_base64_encode(signature_base64, sizeof(signature_base64), &olen, signature, sizeof(signature));
    if (ret != 0 || olen >= sizeof(signature_base64)) {
        hal_log_err("signature_base64 len(%d) is too long, encode ret(%d)", olen, ret);
        return -1;
    }
    signature_base64[olen] = 0;

    unsigned char *tmp_buf = ctx->recv_buf;
    int did_len = strlen(ctx->did);
    if (did_len > sizeof(ctx->recv_buf) - XCP_MAC_LEN || did_len > INT_MAX) {
        hal_log_err("did is too long");
        return -1;
    }
    chacha20Poly1305_encode_did(session_verify_key, (uint8_t *)ctx->did, (int)did_len, tmp_buf);
    unsigned char did[128];
    ret = mbedtls_base64_encode(did, sizeof(did), &olen, tmp_buf, did_len + XCP_MAC_LEN);
    if (ret != 0 || olen >= sizeof(did)) {
        hal_log_err("did len(%d) is too long, encode ret(%d)", olen, ret);
        return -1;
    }
    did[olen] = 0;

    int dev_type_len = strlen(ctx->dev_type);
    chacha20Poly1305_encode_did(session_verify_key, (uint8_t *)ctx->dev_type, dev_type_len, tmp_buf);
    unsigned char dev_type[128];
    ret = mbedtls_base64_encode(dev_type, sizeof(dev_type), &olen, tmp_buf, dev_type_len + XCP_MAC_LEN);
    if (ret != 0 || olen >= sizeof(dev_type)) {
        hal_log_err("dev_type len(%d) is too long, encode ret(%d)", olen, ret);
        return -1;
    }
    dev_type[olen] = 0;
    //hal_log_debug("\nsignature: %s\ndid: %s\ndid_type: %s\n", signature_base64, did, dev_type);
    len = verify_finish_message_create((char *)ctx->send_buf, sizeof(ctx->send_buf), time(NULL), (char *)did, (char *)dev_type, (char *)signature_base64);
    if (len < 0) {
        hal_log_err("create verify-finish message failed");
        return -1;
    }
    hal_log_debug("send verify-finish message(%d):\n%s", len, ctx->send_buf);

    ret = hal_ws_write_text(ctx->ws, ctx->send_buf, len, timeout_ms);
    if (ret != 0) {
        hal_log_err("send verify-finish error, ret(%d)", ret);
        return ret;
    }

    unsigned char session_srv_to_cli_key[32], session_cli_to_srv_key[32];
    hdkf_sha1_generate_encrypt_key(session_share_key, session_srv_to_cli_key, session_cli_to_srv_key);
    //hal_log_debug("session_srv_to_cli_key session_cli_to_srv_key:");
    //hal_log_hex_debug(session_srv_to_cli_key, sizeof(session_srv_to_cli_key));
    //hal_log_hex_debug(session_cli_to_srv_key, sizeof(session_cli_to_srv_key));

    mbedtls_chachapoly_setkey(&ctx->send_ctx, session_cli_to_srv_key);
    mbedtls_chachapoly_setkey(&ctx->recv_ctx, session_srv_to_cli_key);
    ctx->recv_cnt = 0;
    ctx->send_cnt = 0;

    unsigned char buf[256];
    ret = xcp_read(ctx, buf, sizeof(buf), timeout_ms);
    if (ret <= 0) {
        hal_log_err("read server verify-finish error, ret(%d)", ret);
        return ret;
    }
    buf[ret] = 0;
    hal_log_debug("recv server verify-finsh message(%d):\n%s", ret, buf);
    ret = server_verify_finsh_check((char *)buf, ret);
    if (ret != 0) {
        hal_log_err("server_verify_finsh_check fail");
        return -1;
    }
    hal_log_debug("server_verify_finsh_check ok, xcp connect success!");

    return 0;
}
#endif

void xcp_free(void *p)
{
    xcp_ctx_t *ctx = (xcp_ctx_t *)p;
    xcp_disconnect(ctx);
    free(ctx->dev_type);
    free(ctx->did);
#if(XCP_CONNECT_MODE == XCP_KEY_PAIR_MODE)
    mbedtls_chachapoly_free(&ctx->send_ctx);
    mbedtls_chachapoly_free(&ctx->recv_ctx);
#endif
    free(ctx);
}

void *xcp_new(const dev_info_t *dev_info)
{
    xcp_ctx_t *ctx = (xcp_ctx_t *)calloc(1, sizeof(xcp_ctx_t));
	if(!ctx)
	{
		hal_log_err("malloc ctx fail\r\n");
		return NULL;
	}
    if (dev_info == NULL || dev_info->did == NULL || dev_info->dev_type == NULL) {
        free(ctx);
        return NULL;
    }
    ctx->did = strdup(dev_info->did);
    ctx->dev_type = strdup(dev_info->dev_type);
    if (ctx->did == NULL || ctx->dev_type == NULL) {
        free(ctx->dev_type);
        free(ctx->did);
        free(ctx);
        return NULL;
    }

    ctx->dev_cert = dev_info->dev_cert;
    ctx->dev_key = dev_info->dev_prvi_key;
	
#if(XCP_CONNECT_MODE == XCP_KEY_PAIR_MODE)
    size_t olen;
    int ret;
    ret = mbedtls_base64_decode(ctx->cli_pk, sizeof(ctx->cli_pk), &olen, (const uint8_t *)dev_info->DeviceLTPK, strlen(dev_info->DeviceLTPK));
    assert(ret == 0 && olen == sizeof(ctx->cli_pk));
    ret = mbedtls_base64_decode(ctx->cli_sk, sizeof(ctx->cli_sk), &olen, (const uint8_t *)dev_info->DeviceLTSK, strlen(dev_info->DeviceLTSK));
    assert(ret == 0 && olen == sizeof(ctx->cli_sk));
    ret = mbedtls_base64_decode(ctx->srv_pk, sizeof(ctx->srv_pk), &olen, (const uint8_t *)dev_info->ServerLTPK, strlen(dev_info->ServerLTPK));
    assert(ret == 0 && olen == sizeof(ctx->srv_pk));

    mbedtls_chachapoly_init(&ctx->send_ctx);
    mbedtls_chachapoly_init(&ctx->recv_ctx);
#endif

    return ctx;
}

int xcp_connect(void *p, const char *url, int opt_port, uint32_t timeout_ms)
{
    xcp_ctx_t *ctx = (xcp_ctx_t *)p;
	void *ws = NULL;
#if(XCP_CONNECT_MODE == XCP_KEY_PAIR_MODE)
    ws = hal_ws_connect(url, opt_port, NULL, timeout_ms);
#else
	tls_param_t tls_param = {0};
#if(XCP_CONNECT_MODE == XCP_TLS_PSK_MODE)    
	dev_did_info_t info = {0};
    int ret = dev_did_info_get(&info);
	if(ret == 0)	
	{
		tls_param.psk = info.key;
		tls_param.psk_len = strlen(tls_param.psk);
		char psk_id_tmp[50] = {0};
        int psk_id_len = snprintf(psk_id_tmp, sizeof(psk_id_tmp), "%s::device-id", info.did);
        if (psk_id_len < 0 || (size_t)psk_id_len >= sizeof(psk_id_tmp)) {
            hal_log_err("PSK identity is too long");
            return -1;
        }
		// memcpy(psk_id_tmp,info.did,strlen(info.did));
		// memcpy(psk_id_tmp+strlen(psk_id_tmp),"::device-id",strlen("::device-id"));
		tls_param.psk_id = psk_id_tmp;
		tls_param.psk_id_len = psk_id_len;
		hal_log_debug("psk = %s,psk_id = %s\r\n",tls_param.psk,tls_param.psk_id);
	}
#elif(XCP_CONNECT_MODE == XCP_TLS_CRT_MODE)
	tls_param.ca_crt = XCP_CA_CRT_PEM;
	tls_param.ca_crt_len = strlen(XCP_CA_CRT_PEM) + 1;

    tls_param.factory_crt = NULL;
    tls_param.factory_crt_len = 0;

    tls_param.dev_crt = ctx->dev_cert;
    tls_param.dev_crt_len = strlen(ctx->dev_cert) + 1;
    tls_param.private_key = ctx->dev_key;
    tls_param.private_key_len = strlen(ctx->dev_key) + 1;
#endif	
	ws = hal_ws_connect(url, opt_port, &tls_param, timeout_ms);	
#endif
    if (ws == NULL) {
        hal_log_err("xcp websocket connect fail!");
        return -1;
    }
	ctx->ws = ws;
#if(XCP_CONNECT_MODE == XCP_KEY_PAIR_MODE)
    if (_xcp_verify(ctx, timeout_ms) != 0) {
        hal_log_err("xcp verfy fail, disconnect!");
        hal_ws_disconnect(ws);
        ctx->ws = NULL;
        return -1;
    }
#elif(XCP_CONNECT_MODE == XCP_TLS_PSK_MODE)
    if (_xcp_tls_psk_handshake(ctx, timeout_ms) != 0) {
        hal_log_err("_xcp_tls_psk_handshake fail, disconnect!");
        hal_ws_disconnect(ws);
        ctx->ws = NULL;
        return -1;
    }
#endif
    return 0;
}

void xcp_disconnect(void *p)
{
    xcp_ctx_t *ctx = (xcp_ctx_t *)p;
    if (ctx->ws != NULL)
        hal_ws_disconnect(ctx->ws);
    ctx->ws = NULL;
}

int xcp_write(void *p, const unsigned char *buf, int len, uint32_t timeout_ms)
{
    // if (len > XCP_APP_DATA_LEN) {
    //     hal_log_err("app data is too large, maxlen is %d", XCP_APP_DATA_LEN);
    //     return -1;
    // }
    xcp_ctx_t *ctx = (xcp_ctx_t *)p;
    if (ctx == NULL || ctx->ws == NULL || (buf == NULL && len != 0) || len < 0 || len > XCP_APP_DATA_LEN) {
        hal_log_err("invalid xcp_write arguments, len(%d)", len);
        return -1;
    }

#if(XCP_CONNECT_MODE == XCP_KEY_PAIR_MODE)
    unsigned char *tag = ctx->send_buf + len;

    unsigned char nonce[12] = {0};
    int index = 4;
    nonce[index ++] = ctx->send_cnt & 0xff;
    nonce[index ++] = (ctx->send_cnt >> 8) & 0xff;
    nonce[index ++] = (ctx->send_cnt >> 16) & 0xff;
    nonce[index ++] = (ctx->send_cnt >> 24) & 0xff;
    ctx->send_cnt ++;

    mbedtls_chachapoly_encrypt_and_tag(&ctx->send_ctx, len, nonce, NULL, 0, buf, ctx->send_buf, tag);
	return hal_ws_write(ctx->ws, ctx->send_buf, len + XCP_MAC_LEN, timeout_ms);
#else
	return hal_ws_write_text(ctx->ws, buf, len, timeout_ms);
#endif
}

int xcp_read(void *p, unsigned char *buf, int len, uint32_t timeout_ms)
{
#if(XCP_CONNECT_MODE == XCP_KEY_PAIR_MODE)
    xcp_ctx_t *ctx = (xcp_ctx_t *)p;
    int ret = hal_ws_read(ctx->ws, ctx->recv_buf, sizeof(ctx->recv_buf), timeout_ms);
    if (ret <= 0)
        return ret;

    if (ret <= XCP_MAC_LEN) {
        hal_log_err("xcp recv len(%d) err", ret);
        return -1;
    } 
	
	
	int data_len = ret - XCP_MAC_LEN;
    if (buf == NULL || len < 0 || data_len > len) {
        hal_log_err("receive buffer too small, need(%d), capacity(%d)", data_len, len);
        return -1;
    }
    unsigned char *tag = ctx->recv_buf + data_len;

    unsigned char nonce[12] = {0};
    int index = 4;
    nonce[index ++] = ctx->recv_cnt & 0xff;
    nonce[index ++] = (ctx->recv_cnt >> 8) & 0xff;
    nonce[index ++] = (ctx->recv_cnt >> 16) & 0xff;
    nonce[index ++] = (ctx->recv_cnt >> 24) & 0xff;
    ctx->recv_cnt ++;

    ret = mbedtls_chachapoly_auth_decrypt(&ctx->recv_ctx, data_len, nonce, NULL, 0, tag, ctx->recv_buf, buf);
    if (ret != 0) {
        hal_log_err("mbedtls_chachapoly_auth_decrypt ret(%d)", ret);
        return ret;
    }
	return data_len;
#else
    xcp_ctx_t *ctx = (xcp_ctx_t *)p;
    int ret = hal_ws_read(ctx->ws, buf, len, timeout_ms);
        return ret;	
#endif	
}
