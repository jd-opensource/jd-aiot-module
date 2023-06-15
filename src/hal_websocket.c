#include "hal_websocket.h"
#include "hal_tcp.h"
#include "hal_log.h"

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

#define WS_READ_MAX_TIMEOUT         4000 //ms

static int _ws_handshake(int fd, const char *host, int port, const char *path, uint32_t timeout_ms)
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
        hal_log_err("handshake buf size(%d) is to small", sizeof(buf));
        return -1;
    }

    int ret = hal_tcp_write(fd, (uint8_t *)buf, len, timeout_ms);
    if (ret != len) {
        hal_log_err("handshake send fail, ret=%d", ret);
        return -1;
    }

    len = 0;
    do {
        if ((ret = hal_tcp_read(fd, (uint8_t *)buf + len, sizeof(buf) - len, timeout_ms)) <= 0) {
            hal_log_err("handshake read fail, ret=%d", ret);
            return -1;
        }
        len += ret;
        buf[len] = '\0';
        hal_log_debug("Read header chunk %d, current header size %d :\n%s", ret, len, buf);
    } while (NULL == strstr(buf, "\r\n\r\n") && len < sizeof(buf));

    if (strcasestr(buf, "Sec-WebSocket-Accept:") == NULL) {
        hal_log_err("handshake Sec-WebSocket-Accept not found");
        return -1;
    }

    hal_log_info("websocket connect success!");
    return 0;
}

int hal_ws_connect(const char *host, int port, const char *path, uint32_t timeout_ms)
{
    int ret = hal_tcp_connect(host, port, timeout_ms);
    if (ret < 0)
        return ret;

    int fd = ret;
    if (_ws_handshake(fd, host, port, path, timeout_ms) != 0) {
        hal_tcp_disconnect(fd);
        return -1;
    }

    return fd;
}

void hal_ws_disconnect(int fd)
{
    hal_tcp_disconnect(fd);
}

static int _ws_write(int fd, int opcode, int mask_flag, const uint8_t *buffer, int len, uint32_t timeout_ms)
{
    uint8_t *send_buf = malloc(len + MAX_WEBSOCKET_HEADER_SIZE);
    uint8_t *ws_header = send_buf;

    // uint8_t ws_header[MAX_WEBSOCKET_HEADER_SIZE];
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

        uint8_t *pbuf = send_buf + header_len;
        for (int i = 0; i < len; ++i)
            pbuf[i] = (buffer[i] ^ mask[i % 4]);
    } else {
        uint8_t *pbuf = send_buf + header_len;
        memcpy(pbuf, buffer, len);
    }

    int ret = hal_tcp_write(fd, send_buf, header_len + len, timeout_ms);

    free(send_buf);

    if (ret != header_len + len) {
        hal_log_err("websocket write error, want=%d, ret=%d", header_len + len, ret);
        return -1;
    }

    return 0;
}

int hal_ws_write(int fd, const uint8_t *buf, int len, uint32_t timeout_ms)
{
    if (len == 0)
        return 0;

    return _ws_write(fd, WS_OPCODE_BINARY | WS_FIN, WS_MASK, buf, len, timeout_ms);
}

int hal_ws_write_text(int fd, const uint8_t *buf, int len, uint32_t timeout_ms)
{
    if (len == 0)
        return 0;

    return _ws_write(fd, WS_OPCODE_TEXT | WS_FIN, WS_MASK, buf, len, timeout_ms);
}

static int _ws_handle_control_frame(int fd, uint32_t timeout_ms, uint32_t payload_len, int opcode)
{
    uint8_t buf[512];
    if (payload_len > sizeof(buf)) {
        hal_log_err("Not enough room for reading control frames (need=%d, max_allowed=%d)", payload_len, sizeof(buf));
        return -1;
    }

    if (payload_len) {
        int ret = hal_tcp_read_len(fd, buf, payload_len, timeout_ms);
        if (ret != payload_len) {
            hal_log_err("Control frame (opcode=%d) payload read failed (payload_len=%d, read_len=%d)", opcode, payload_len, ret);
            return -1;
        }
        buf[sizeof(buf) - 1] = 0;
        hal_log_debug("Control frame (opcode=%d) (payload_len=%d):\n%s", opcode, payload_len, buf);
    }

    if (opcode == WS_OPCODE_PING) {
        int ret = _ws_write(fd, WS_OPCODE_PONG | WS_FIN, WS_MASK, buf, payload_len, timeout_ms);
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

        if (_ws_write(fd, WS_OPCODE_CLOSE | WS_FIN, WS_MASK, NULL,0, timeout_ms) != 0) {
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

int hal_ws_read(int fd,uint8_t *buf, int len, uint32_t timeout_ms)
{
    uint8_t ws_header[MAX_WEBSOCKET_HEADER_SIZE];
    uint8_t *data_ptr = ws_header;

    int headerLen = 2;
    int ret = hal_tcp_read(fd, ws_header, headerLen, timeout_ms);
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
        ret = hal_tcp_read(fd, data_ptr, headerLen, timeout_ms);
        if (ret != headerLen) {
            hal_log_err("read extend_len(%d) error, ret = %d", headerLen, ret);
            return -1;
        }
        payload_len = data_ptr[0] << 8 | data_ptr[1];
    } else if (payload_len == 127) {
        headerLen = 8;
        ret = hal_tcp_read(fd, data_ptr, headerLen, timeout_ms);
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
        return _ws_handle_control_frame(fd, WS_READ_MAX_TIMEOUT, payload_len, opcode);

    uint32_t drop_len = 0;

    if (len < payload_len) {
        drop_len = payload_len - len;
        payload_len = len;
        hal_log_warn("read buf len(%d) too small, drop len %d", len, drop_len);
    }

    if (payload_len) {
        ret = hal_tcp_read_len(fd, buf, payload_len, WS_READ_MAX_TIMEOUT);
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
            ret = hal_tcp_read_len(fd, tmp_buf, len, WS_READ_MAX_TIMEOUT);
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

int hal_ws_send_close_frame(int fd, uint32_t timeout)
{
    int ret = _ws_write(fd, WS_OPCODE_CLOSE | WS_FIN, WS_MASK, NULL, 0, timeout);
    if (ret != 0) {
        hal_log_info("ws close frame send fail");
    }
    return ret;
}

int hal_ws_send_ping_frame(int fd, uint32_t timeout)
{
    int ret = _ws_write(fd, WS_OPCODE_PING | WS_FIN, WS_MASK, NULL, 0, timeout);
    if (ret != 0) {
        hal_log_info("ws ping frame send fail");
    }
    return ret;
}

