#include "hal_websocket.h"
#include "hal_network.h"
#include "hal_log.h"
#include "url_parse.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>
#include <limits.h>

#include "mbedtls/base64.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/sha1.h"


#define WS_FIN                      0x80
#define WS_OPCODE_CONT              0x00
#define WS_OPCODE_TEXT              0x01
#define WS_OPCODE_BINARY            0x02
#define WS_OPCODE_CLOSE             0x08
#define WS_OPCODE_PING              0x09
#define WS_OPCODE_PONG              0x0a
#define WS_OPCODE_CONTROL_FRAME     0x08

#define WS_MASK                     0x80
#define WS_SIZE16                   126
#define WS_SIZE64                   127
#define MAX_WEBSOCKET_HEADER_SIZE   16

#define WS_READ_MAX_TIMEOUT         5000 //ms


#define WS_HANDSHAKE_KEY_LEN        24
#define WS_HANDSHAKE_ACCEPT_LEN     28
#define WS_HANDSHAKE_GUID           "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

static int _ws_case_equal(const char *value, size_t value_len, const char *expected)
{
    size_t expected_len = strlen(expected);

    if (value_len != expected_len)
        return 0;

    for (size_t i = 0; i < value_len; ++i) {
        if (tolower((unsigned char)value[i]) != tolower((unsigned char)expected[i]))
            return 0;
    }

    return 1;
}

static int _ws_value_has_token(const char *value, size_t value_len, const char *expected)
{
    const char *end = value + value_len;

    while (value < end) {
        const char *token_end = value;

        while (value < end && (*value == ' ' || *value == '\t'))
            ++value;
        token_end = value;
        while (token_end < end && *token_end != ',')
            ++token_end;

        const char *trimmed_end = token_end;
        while (trimmed_end > value && (trimmed_end[-1] == ' ' || trimmed_end[-1] == '\t'))
            --trimmed_end;

        if (_ws_case_equal(value, (size_t)(trimmed_end - value), expected))
            return 1;

        value = token_end < end ? token_end + 1 : end;
    }

    return 0;
}

static int _ws_is_header_name_char(unsigned char c)
{
    return isalnum(c) || c == '!' || c == '#' || c == '$' || c == '%' || c == '&' ||
           c == '\'' || c == '*' || c == '+' || c == '-' || c == '.' || c == '^' ||
           c == '_' || c == '`' || c == '|' || c == '~';
}

static int _ws_create_handshake_values(char key[WS_HANDSHAKE_KEY_LEN + 1],
                                       char accept[WS_HANDSHAKE_ACCEPT_LEN + 1])
{
    static const unsigned char personalization[] = "xcp-websocket-handshake";
    unsigned char nonce[16];
    unsigned char digest[20];
    char accept_source[WS_HANDSHAKE_KEY_LEN + sizeof(WS_HANDSHAKE_GUID)];
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context ctr_drbg;
    size_t output_len;
    int ret;

    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&ctr_drbg);

    ret = mbedtls_ctr_drbg_seed(&ctr_drbg, mbedtls_entropy_func, &entropy,
                                personalization, sizeof(personalization) - 1);
    if (ret != 0) {
        hal_log_err("handshake random seed failed, ret(-0x%04x)", -ret);
        goto end;
    }

    ret = mbedtls_ctr_drbg_random(&ctr_drbg, nonce, sizeof(nonce));
    if (ret != 0) {
        hal_log_err("handshake random generation failed, ret(-0x%04x)", -ret);
        goto end;
    }

    ret = mbedtls_base64_encode((unsigned char *)key, WS_HANDSHAKE_KEY_LEN + 1,
                                &output_len, nonce, sizeof(nonce));
    if (ret != 0 || output_len != WS_HANDSHAKE_KEY_LEN) {
        hal_log_err("handshake key encoding failed, ret(-0x%04x)", -ret);
        ret = -1;
        goto end;
    }
    key[output_len] = '\0';

    ret = snprintf(accept_source, sizeof(accept_source), "%s%s", key, WS_HANDSHAKE_GUID);
    if (ret < 0 || (size_t)ret >= sizeof(accept_source)) {
        ret = -1;
        goto end;
    }

    ret = mbedtls_sha1((const unsigned char *)accept_source, (size_t)ret, digest);
    if (ret != 0) {
        hal_log_err("handshake accept hash failed, ret(-0x%04x)", -ret);
        goto end;
    }

    ret = mbedtls_base64_encode((unsigned char *)accept, WS_HANDSHAKE_ACCEPT_LEN + 1,
                                &output_len, digest, sizeof(digest));
    if (ret != 0 || output_len != WS_HANDSHAKE_ACCEPT_LEN) {
        hal_log_err("handshake accept encoding failed, ret(-0x%04x)", -ret);
        ret = -1;
        goto end;
    }

    ret = 0;

end:
    mbedtls_ctr_drbg_free(&ctr_drbg);
    mbedtls_entropy_free(&entropy);
    return ret;
}

static int _ws_validate_handshake_response(char *response, const char *expected_accept)
{
    char *headers_end = strstr(response, "\r\n\r\n");
    char *line_end;
    char *line;
    int has_upgrade = 0;
    int has_connection_upgrade = 0;
    int has_accept = 0;

    if (headers_end == NULL) {
        hal_log_err("handshake response headers incomplete");
        return -1;
    }

    line_end = strstr(response, "\r\n");
    if (line_end == NULL || line_end - response < 13 ||
        memcmp(response, "HTTP/1.1 101", 12) != 0 || response[12] != ' ') {
        hal_log_err("handshake HTTP status is not 101");
        return -1;
    }

    line = line_end + 2;
    while (line < headers_end) {
        char *colon;
        char *value;
        char *value_end;
        size_t name_len;

        line_end = strstr(line, "\r\n");
        if (line_end == NULL || line_end > headers_end) {
            hal_log_err("handshake response header is malformed");
            return -1;
        }

        colon = memchr(line, ':', (size_t)(line_end - line));
        if (colon == NULL || colon == line) {
            hal_log_err("handshake response header is malformed");
            return -1;
        }

        name_len = (size_t)(colon - line);
        for (size_t i = 0; i < name_len; ++i) {
            if (!_ws_is_header_name_char((unsigned char)line[i])) {
                hal_log_err("handshake response header name is malformed");
                return -1;
            }
        }

        value = colon + 1;
        while (value < line_end && (*value == ' ' || *value == '\t'))
            ++value;
        value_end = line_end;
        while (value_end > value && (value_end[-1] == ' ' || value_end[-1] == '\t'))
            --value_end;

        if (_ws_case_equal(line, name_len, "Upgrade")) {
            has_upgrade |= _ws_value_has_token(value, (size_t)(value_end - value), "websocket");
        } else if (_ws_case_equal(line, name_len, "Connection")) {
            has_connection_upgrade |= _ws_value_has_token(value, (size_t)(value_end - value), "Upgrade");
        } else if (_ws_case_equal(line, name_len, "Sec-WebSocket-Accept")) {
            if (has_accept || (size_t)(value_end - value) != WS_HANDSHAKE_ACCEPT_LEN ||
                memcmp(value, expected_accept, WS_HANDSHAKE_ACCEPT_LEN) != 0) {
                hal_log_err("handshake Sec-WebSocket-Accept is invalid");
                return -1;
            }
            has_accept = 1;
        }

        line = line_end + 2;
    }

    if (!has_upgrade) {
        hal_log_err("handshake Upgrade header is invalid");
        return -1;
    }
    if (!has_connection_upgrade) {
        hal_log_err("handshake Connection header is invalid");
        return -1;
    }
    if (!has_accept) {
        hal_log_err("handshake Sec-WebSocket-Accept not found");
        return -1;
    }

    return 0;
}

static int _ws_handshake(network_t *pNetwork, const char *host, int port, char *path, uint32_t timeout_ms)
{
    char key[WS_HANDSHAKE_KEY_LEN + 1];
    char expected_accept[WS_HANDSHAKE_ACCEPT_LEN + 1];
    char buf[512];
    int ret = _ws_create_handshake_values(key, expected_accept);
    if (ret != 0)
        return -1;

    int len = snprintf(buf, sizeof(buf),
                       "GET %s HTTP/1.1\r\n"
                       "Connection: Upgrade\r\n"
                       "Host: %s:%d\r\n"
                       "Upgrade: websocket\r\n"
                       "Sec-WebSocket-Version: 13\r\n"
                       "Sec-WebSocket-Key: %s\r\n\r\n", path, host, port, key);

    if (len < 0 || (size_t)len >= sizeof(buf)) {
        hal_log_err("handshake buf size(%d) is too small for header(%d)", sizeof(buf), len);
        return -1;
    }

    ret = pNetwork->write(pNetwork, (uint8_t *)buf, len, timeout_ms);
    if (ret != len) {
        hal_log_err("handshake write fail, ret(%d), want(%d)", ret, len);
        return -1;
    }

    len = 0;
    do {
        ret = pNetwork->read(pNetwork, (uint8_t *)buf + len, sizeof(buf) - 1 - len, timeout_ms);
        if (ret <= 0) {
            hal_log_err("handshake read fail, ret(%d)", ret);
            return -1;
        }
        len += ret;
        buf[len] = 0;
        hal_log_debug("handshake recv(%d):\n%s", len, buf);
    } while (strstr(buf, "\r\n\r\n") == NULL && (size_t)len < sizeof(buf) - 1);

    if (_ws_validate_handshake_response(buf, expected_accept) != 0)
        return -1;

    hal_log_debug("websocket handshake success");
    return 0;
}

void *hal_ws_connect(const char *url, int opt_port, const tls_param_t *tls_param, uint32_t timeout_ms)
{
    char host[128], path[128], scheme[8];
    int port;
    network_t *pNetwork;

    if(0 != url_parse(url, scheme, sizeof(scheme), host, sizeof(host), &port, path, sizeof(path))) {
        hal_log_err("url parse fail! (%s)", url);
        return NULL;
    }

    if (port == 0)
        port = opt_port;

    if (tls_param || !strcmp(scheme, "wss")) {
        pNetwork = network_new(NETWORK_TLS);
        network_tls_set_params(pNetwork, tls_param);
        if (port == 0)
            port = 443;
    } else {
        pNetwork = network_new(NETWORK_TCP);
        if (port == 0)
            port = 80;
    }
    if (pNetwork == NULL) {
        hal_log_err("network allocation failed");
        return NULL;
    }

    if (pNetwork->connect(pNetwork, host, port, timeout_ms) != 0) {
        hal_log_err("network connect fail");
        goto fail;
    }

    if (_ws_handshake(pNetwork, host, port, path, timeout_ms) != 0) {
        hal_log_err("websocket handshake failed");
        goto fail;
    }

    return pNetwork;

fail:
    network_delete(pNetwork);
    return NULL;
}

void hal_ws_disconnect(void *ctx)
{
    network_delete((network_t *)ctx);
}

static int _ws_write(network_t *pNetwork, int opcode, int mask_flag, const uint8_t *buffer, int len, uint32_t timeout_ms)
{
    if (pNetwork == NULL || pNetwork->write == NULL) {
        hal_log_err("invalid websocket write context");
        return -1;
    }
    if (len < 0 || (len > 0 && buffer == NULL)) {
        hal_log_err("invalid websocket write buffer or length");
        return -1;
    }
    if ((size_t)len > SIZE_MAX - MAX_WEBSOCKET_HEADER_SIZE ||
        len > INT_MAX - MAX_WEBSOCKET_HEADER_SIZE) {
        hal_log_err("websocket write length is too large");
        return -1;
    }

    size_t packet_size = (size_t)len + MAX_WEBSOCKET_HEADER_SIZE;
    uint8_t *packet = (uint8_t *)malloc(packet_size);
    if (packet == NULL) {
        hal_log_err("mem oob");
        return -1;
    }

    uint8_t *ws_header = packet;
    int header_len = 0;

    ws_header[header_len++] = opcode;

    if (len <= 125) {
        ws_header[header_len++] = (uint8_t)(len | mask_flag);
    } else if (len < 65536) {
        ws_header[header_len++] = WS_SIZE16 | mask_flag;
        ws_header[header_len++] = (uint8_t)(len >> 8);
        ws_header[header_len++] = (uint8_t)(len & 0xFF);
    } else {
        ws_header[header_len++] = WS_SIZE64 | mask_flag;
        /* Support maximum 4 bytes length */
        ws_header[header_len++] = 0; //(uint8_t)((len >> 56) & 0xFF);
        ws_header[header_len++] = 0; //(uint8_t)((len >> 48) & 0xFF);
        ws_header[header_len++] = 0; //(uint8_t)((len >> 40) & 0xFF);
        ws_header[header_len++] = 0; //(uint8_t)((len >> 32) & 0xFF);
        ws_header[header_len++] = (uint8_t)((len >> 24) & 0xFF);
        ws_header[header_len++] = (uint8_t)((len >> 16) & 0xFF);
        ws_header[header_len++] = (uint8_t)((len >> 8) & 0xFF);
        ws_header[header_len++] = (uint8_t)((len >> 0) & 0xFF);
    }

    if (mask_flag) {
        uint8_t *mask = &ws_header[header_len];

        uint32_t rand_num = rand();
        mask[0] = rand_num >> 24;
        mask[1] = rand_num >> 16;
        mask[2] = rand_num >> 8;
        mask[3] = rand_num >> 0;
        header_len += 4;

        uint8_t *pbuf = packet + header_len;
        for (int i = 0; i < len; ++i)
            pbuf[i] = (buffer[i] ^ mask[i % 4]);
    } else if (len > 0) {
        memcpy(packet + header_len, buffer, (size_t)len);
    }

    int ret = pNetwork->write(pNetwork, packet, header_len + len, timeout_ms);
    free(packet);

    if (ret != header_len + len) {
        hal_log_err("websocket write error, want=%d, ret=%d", header_len + len, ret);
        return -1;
    }

    return 0;
}

int hal_ws_write(void *ctx, const uint8_t *buf, int len, uint32_t timeout_ms)
{
    if (len == 0)
        return 0;

    return _ws_write((network_t *)ctx, WS_OPCODE_BINARY | WS_FIN, WS_MASK, buf, len, timeout_ms);
}

int hal_ws_write_text(void *ctx, const uint8_t *buf, int len, uint32_t timeout_ms)
{
    if (len == 0)
        return 0;

    return _ws_write((network_t *)ctx, WS_OPCODE_TEXT | WS_FIN, WS_MASK, buf, len, timeout_ms);
}

static int _ws_handle_control_frame(network_t *pNetwork, uint32_t timeout_ms, uint32_t payload_len, int opcode)
{
    /* RFC 6455: control frame payload must be <= 125 bytes */
    uint8_t buf[125];
    if (payload_len > sizeof(buf)) {
        hal_log_err("Not enough room for reading control frames (need=%d, max_allowed=%d)", payload_len, sizeof(buf));
        return -1;
    }

    if (payload_len) {
        int ret = network_read_len(pNetwork, buf, payload_len, timeout_ms);
        if (ret != payload_len) {
            hal_log_err("Control frame (opcode=%d) payload read failed (payload_len=%d, read_len=%d)", opcode, payload_len, ret);
            return -1;
        }
        hal_log_debug("Control frame (opcode=%d) (payload_len=%d)", opcode, payload_len);
        hal_log_hex_debug(buf, payload_len);
    }

    if (opcode == WS_OPCODE_PING) {
        int ret = _ws_write(pNetwork, WS_OPCODE_PONG | WS_FIN, WS_MASK, buf, payload_len, timeout_ms);
        if (ret != 0) {
            hal_log_err("PONG send failed");
            return -1;
        }
        hal_log_debug("PONG sent correctly (payload_len=%d)", payload_len);
        return 0;
    } else if (opcode == WS_OPCODE_CLOSE) {
        // handle CLOSE by the server: send a zero payload frame
        if (payload_len >= 2) {     // if some payload, print out the status code
            uint16_t code = (uint16_t)(buf[0] << 8 | buf[1]);
            hal_log_info("Got CLOSE frame with status code=%u", code);
        }

        if (_ws_write(pNetwork, WS_OPCODE_CLOSE | WS_FIN, 0, NULL,0, timeout_ms) != 0) {
            hal_log_err("Sending CLOSE frame with 0 payload failed");
            return -1;
        }
        hal_log_debug("CLOSE frame with no payload sent correctly");
        return 1;
    } else if (opcode == WS_OPCODE_PONG) {
        hal_log_debug("Received PONG frame with payload=%d", payload_len);
        return 0;
    }
    hal_log_info("unkown opcode %d", opcode);
    return 0;
}

int hal_ws_read(void *ctx, uint8_t *buf, int len, uint32_t timeout_ms)
{
    if (ctx == NULL || len < 0 || (len > 0 && buf == NULL)) {
        hal_log_err("invalid websocket read context, buffer, or length");
        return -1;
    }

    network_t *pNetwork = (network_t *)ctx;

    uint8_t ws_header[MAX_WEBSOCKET_HEADER_SIZE];
    uint8_t *data_ptr = ws_header;

    int header_len = 2;
    int ret = network_read_len(pNetwork, ws_header, header_len, timeout_ms);
    if (ret == 0) {
        return 0;
    } else if (ret != header_len) {
        hal_log_err("read header err, ret=%d", ret);
        return -1;
    }

    uint8_t opcode = ws_header[0] & 0x0f;
    uint8_t mask = (ws_header[1] >> 7) & 0x01;
    uint32_t payload_len = ws_header[1] & 0x7f;

    data_ptr += header_len;

    if (payload_len == 126) {
        header_len = 2;
        ret = pNetwork->read(pNetwork, data_ptr, header_len, timeout_ms);
        if (ret != header_len) {
            hal_log_err("read extend_len(%d) error, ret = %d", header_len, ret);
            return -1;
        }
        payload_len = data_ptr[0] << 8 | data_ptr[1];
    } else if (payload_len == 127) {
        header_len = 8;
        ret = pNetwork->read(pNetwork, data_ptr, header_len, timeout_ms);
        if (ret != header_len) {
            hal_log_err("read extend_len(%d) error, ret = %d", header_len, ret);
            return -1;
        }
        if (data_ptr[0] != 0 || data_ptr[1] != 0 || data_ptr[2] != 0 || data_ptr[3] != 0) {
            hal_log_err("payload_len is too big");
            return -1;
        } else {
            payload_len = data_ptr[4] << 24 | data_ptr[5] << 16 | data_ptr[6] << 8 | data_ptr[7];
        }
    }
    //hal_log_debug("Opcode: %d, mask: %d, len: %d", opcode, mask, payload_len);

    if (mask) {
        hal_log_err("server -> client, mask flag set");
        return -1;
    }

    if (opcode & WS_OPCODE_CONTROL_FRAME)
        return _ws_handle_control_frame(pNetwork, WS_READ_MAX_TIMEOUT, payload_len, opcode);

    uint32_t drop_len = 0;

    if (len < payload_len) {
        drop_len = payload_len - len;
        payload_len = len;
        hal_log_warn("read buf len(%d) too small, drop len %d", len, drop_len);
    }

    if (payload_len) {
        ret = network_read_len(pNetwork, buf, payload_len, WS_READ_MAX_TIMEOUT);
        if (ret != payload_len) {
            hal_log_err("read payload_len err, ret=%d, want=%d", ret, payload_len);
            return -1;
        }
    }

    if (drop_len) {
        hal_log_warn("need drop data len = %d", drop_len);
        uint8_t tmp_buf[512];
        while (drop_len) {
            int len = drop_len;
            if (drop_len > sizeof(tmp_buf))
                len = sizeof(tmp_buf);
            ret = network_read_len(pNetwork, tmp_buf, len, WS_READ_MAX_TIMEOUT);
            if (ret != len) {
                hal_log_err("read payload_len(drop) err, ret=%d, want=%d", ret, len);
                break;
            }
            drop_len -= len;
        }
        if (drop_len) {
            hal_log_err("read payload_len(drop) err, remain=%d", drop_len);
            return -1;
        }
    }

    return payload_len;
}

int hal_ws_send_close_frame(void *ctx, uint32_t timeout_ms)
{
    int ret = _ws_write((network_t *)ctx, WS_OPCODE_CLOSE | WS_FIN, 0, NULL, 0, timeout_ms);
    if (ret != 0) {
        hal_log_info("ws close frame send fail");
    }
    return ret;
}

int hal_ws_send_ping_frame(void *ctx, uint32_t timeout_ms)
{
    int ret = _ws_write((network_t *)ctx, WS_OPCODE_PING | WS_FIN, 0, NULL, 0, timeout_ms);
    if (ret != 0) {
        hal_log_info("ws ping frame send fail");
    }
    return ret;
}
