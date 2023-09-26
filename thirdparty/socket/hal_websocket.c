#include "hal_websocket.h"
#include "hal_network.h"
#include "hal_log.h"
#include "url_parse.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>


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


static int _ws_handshake(network_t *pNetwork, const char *host, int port, char *path, uint32_t timeout_ms)
{
    char buf[512];
    int len = snprintf(buf, sizeof(buf),
                         "GET %s HTTP/1.1\r\n"
                         "Connection: Upgrade\r\n"
                         "host: %s:%d\r\n"
                         "Upgrade: websocket\r\n"
                         "Sec-WebSocket-Version: 13\r\n"
                         "Sec-WebSocket-Key: %s\r\n\r\n", path, host, port, "w4v7O6xFTi36lq3RNcgctw==");

    if (len >= sizeof(buf)) {
        hal_log_err("handshake buf size(%d) is too small for header(%d)", sizeof(buf), len);
        return -1;
    }

    int ret = pNetwork->write(pNetwork, (uint8_t *)buf, len, timeout_ms);
    if (ret != len) {
        hal_log_err("handshake write fail, ret(%d), want(%d)", ret, len);
        return -1;
    }

    len = 0;
    do {
        if ((ret = pNetwork->read(pNetwork, (uint8_t *)buf + len, sizeof(buf) - 1 - len, timeout_ms)) <= 0) {
            hal_log_err("handshake read fail, ret(%d)", ret);
            return -1;
        }
        len += ret;
        buf[len] = 0;
        hal_log_debug("handshake recv(%d):\n%s", len, buf);
    } while (NULL == strstr(buf, "\r\n\r\n") && len < sizeof(buf) - 1);

    if (strcasestr(buf, "Sec-WebSocket-Accept:") == NULL) {
        hal_log_err("handshake Sec-WebSocket-Accept not found");
        return -1;
    }

    hal_log_debug("websocket handshake success");
    return 0;
}

void *hal_ws_connect(const char *url, int opt_port, const tls_param_t *tls_param, uint32_t timeout_ms)
{
    char host[128], path[64], scheme[8];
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

    if (pNetwork->connect(pNetwork, host, port, timeout_ms) != 0) {
        hal_log_err("network connect fail");
        goto fail;
    }

    if (_ws_handshake(pNetwork, host, port, path, timeout_ms) != 0) {
        pNetwork->disconnect(pNetwork);
        goto fail;
    }

    return pNetwork;

fail:
    network_delete(pNetwork);
    return NULL;
}

void hal_ws_disconnect(void *ctx)
{
    network_t *pNetwork = (network_t *)ctx;
    pNetwork->disconnect(pNetwork);
    network_delete(pNetwork);
}

static int _ws_write(network_t *pNetwork, int opcode, int mask_flag, const uint8_t *buffer, int len, uint32_t timeout_ms)
{
    uint8_t *packet = malloc(len + MAX_WEBSOCKET_HEADER_SIZE);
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
    } else {
        memcpy(packet + header_len, buffer, len);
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
    uint8_t buf[512];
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
        buf[sizeof(buf) - 1] = 0;
        hal_log_debug("Control frame (opcode=%d) (payload_len=%d):\n%s", opcode, payload_len, buf);
    }

    if (opcode == WS_OPCODE_PING) {
        int ret = _ws_write(pNetwork, WS_OPCODE_PONG | WS_FIN, 0, buf, payload_len, timeout_ms);
        if (ret != 0) {
            hal_log_err("PONG send failed");
            return -1;
        }
        hal_log_debug("PONG sent correctly (payload_len=%d)", payload_len);
        return 0;
    } else if (opcode == WS_OPCODE_CLOSE) {
        // handle CLOSE by the server: send a zero payload frame
        if (payload_len > 0) {     // if some payload, print out the status code
            uint16_t *code = (uint16_t *) buf;
            hal_log_info("Got CLOSE frame with status code=%u", *code);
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
    network_t *pNetwork = (network_t *)ctx;

    uint8_t ws_header[MAX_WEBSOCKET_HEADER_SIZE];
    uint8_t *data_ptr = ws_header;

    int headerLen = 2;
    int ret = pNetwork->read(pNetwork, ws_header, headerLen, timeout_ms);
    if (ret == 0) {
        return 0;
    } else if ((ret < 0) || (ret != headerLen)) {
        hal_log_err("read header err, ret=%d", ret);
        return -1;
    }

    uint8_t opcode = ws_header[0] & 0x0f;
    uint8_t mask = (ws_header[1] >> 7) & 0x01;
    uint32_t payload_len = ws_header[1] & 0x7f;

    data_ptr += headerLen;

    if (payload_len == 126) {
        headerLen = 2;
        ret = pNetwork->read(pNetwork, data_ptr, headerLen, timeout_ms);
        if (ret != headerLen) {
            hal_log_err("read extend_len(%d) error, ret = %d", headerLen, ret);
            return -1;
        }
        payload_len = data_ptr[0] << 8 | data_ptr[1];
    } else if (payload_len == 127) {
        headerLen = 8;
        ret = pNetwork->read(pNetwork, data_ptr, headerLen, timeout_ms);
        if (ret != headerLen) {
            hal_log_err("read extend_len(%d) error, ret = %d", headerLen, ret);
            return -1;
        }
        if (data_ptr[0] != 0 || data_ptr[1] != 0 || data_ptr[2] != 0 || data_ptr[3] != 0) {
            hal_log_err("payload_len is too big");
            return -1;
        } else {
            payload_len = data_ptr[4] << 24 | data_ptr[5] << 16 | data_ptr[6] << 8 | data_ptr[7];
        }
    }
    hal_log_debug("Opcode: %d, mask: %d, len: %d", opcode, mask, payload_len);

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

#ifdef RT_USING_FINSH
#include "rt_shell.h"
#include "utlist.h"

typedef struct ws_ctx {
    struct ws_ctx *next;
    void *p;
} ws_ctx_t;

static ws_ctx_t *_ws_ctx_list = NULL;

#define SHELL_DEFAULT_WEBSOCKET_OP_TIMEOUT        5000

int cmd_websocket(int argn, char **argv)
{
    if (argn < 2) {
        hal_log_info("usage: %s [op]\n    connect\n    close\n    write\n    read\n    dump", argv[0]);
        return 0;
    }

    const char *op = argv[1];
    if (!strcmp(op, "connect")) {
        if (argn < 3) {
            hal_log_info("usage: %s connect url port", argv[0]);
            return 0;
        }
        const char *url = argv[2];
        int port = 0;
        if (argn >= 4)
            port = atoi(argv[3]);
        void *p = hal_ws_connect(url, port, NULL, SHELL_DEFAULT_WEBSOCKET_OP_TIMEOUT);
        if (p != NULL) {
            ws_ctx_t *ctx = calloc(1, sizeof(ws_ctx_t));
            ctx->p = p;
            LL_APPEND(_ws_ctx_list, ctx);
            hal_log_info("connect success, ctx(%p)", p);
        }
    } else if (!strcmp(op, "close")) {
        if (argn < 3) {
            hal_log_info("usage: %s close id", argv[0]);
            return 0;
        }
        int id = atoi(argv[2]);
        int i = 0;
        ws_ctx_t *el;
        LL_FOREACH(_ws_ctx_list, el)
            if (i ++ == id)
                break;

        if (el) {
            hal_log_info("websocket(%d) close", id);
            hal_ws_send_close_frame(el->p, SHELL_DEFAULT_WEBSOCKET_OP_TIMEOUT);
            hal_ws_disconnect(el->p);
            LL_DELETE(_ws_ctx_list, el);
            free(el);
        } else {
            hal_log_warn("not find websocket(%d)", id);
        }
    } else if (!strcmp(op, "read")) {
        if (argn < 3) {
            hal_log_info("usage: %s read id", argv[0]);
            return 0;
        }
        int id = atoi(argv[2]);
        int i = 0;
        ws_ctx_t *el;
        LL_FOREACH(_ws_ctx_list, el)
            if (i ++ == id)
                break;

        if (el) {
            while (1) {
                uint8_t buf[1024];
                int ret = hal_ws_read(el->p, buf, sizeof(buf) - 1, 100);
                if (ret >= 0) {
                    buf[ret] = 0;
                    hal_log_info("websocket(%d), recv(%d):\n%s", id, ret, buf);
                    if (ret == 0)
                        break;
                } else {
                    hal_log_err("websocket(%d), read err, ret(%d), close!", id, ret);
                    hal_ws_disconnect(el->p);
                    LL_DELETE(_ws_ctx_list, el);
                    free(el);
                    break;
                }
            }
        } else {
            hal_log_warn("not find socket %d", id);
        }
    } else if (!strcmp(op, "write")) {
        if (argn < 4) {
            hal_log_info("usage: %s write id xxxstr_infoxxx", argv[0]);
            return 0;
        }
        int id = atoi(argv[2]);
        int i = 0;
        ws_ctx_t *el;
        LL_FOREACH(_ws_ctx_list, el)
            if (i++ == id)
                break;
        if (el) {
            const char *dat = argv[3];
            int len = strlen(dat);
            int ret = hal_ws_write_text(el->p, (const uint8_t *)dat, len, SHELL_DEFAULT_WEBSOCKET_OP_TIMEOUT);
            if (ret != len) {
                hal_log_err("websocket(%d), write err, ret(%d), want(%d), close!", id, ret, len);
                hal_ws_disconnect(el->p);
                LL_DELETE(_ws_ctx_list, el);
                free(el);
            }
        } else {
            hal_log_warn("not find socket %d", id);
        }
    } else if (!strcmp(op, "dump")) {
        hal_log_info("websocket dump:");
        int id = 0;
        ws_ctx_t *el;
        LL_FOREACH(_ws_ctx_list, el) {
            hal_log_info("websocket(%d) %p", id, el->p);
            id ++;
        }
    } else {
        hal_log_warn("unkown op %s", op);
    }
    return 0;
}
MSH_CMD_EXPORT_ALIAS(cmd_websocket, ws, cmd websocket.);

void ws_shell_debug(void)
{
}

#endif
