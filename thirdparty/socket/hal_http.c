#include "hal_http.h"
#include "hal_network.h"
#include "hal_log.h"
#include "url_parse.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define CONTENT_LENGTH      "Content-Length: "
#define CONTENT_RANGE       "Content-Range: bytes "
#define CONNECTION_CLOSE    "Connection: close"
#define TRANSFER_ENCODING   "Transfer-Encoding: "

#define HTTP_DEFAULT_TIMEOUT        5000
#define HTTP_DEFAULT_BUF_SIZE       4096

static network_t *_http_connect(const char *url, int opt_port)
{
    char host[128], path[256], scheme[8];
    int port;

    int ret = url_parse(url, scheme, sizeof(scheme), host, sizeof(host), &port, path, sizeof(path));
    if (ret != 0) {
        hal_log_err("url(%s) parse fail", url);
        return NULL;
    }

    hal_log_debug("parse url [%s://%s:%d%s]", scheme, host, port, path);
    if (port == 0)
        port = opt_port;

    network_t *network;
    if (!strcmp(scheme, "http")) {
        network = network_new(NETWORK_TCP);
        if (port == 0)
            port = 80;
    } else {
        network = network_new(NETWORK_TLS);
        if (port == 0)
            port = 443;
    }

    ret = network->connect(network, host, port, HTTP_DEFAULT_TIMEOUT);
    if (ret != 0) {
        hal_log_err("connect to [%s:%d] error!", host, port);
        network_delete(network);
        return NULL;
    }

    return network;
}

static int _http_send_post_header(network_t *network, char *buf, const char *url, int content_len)
{
    char host[128], path[256], scheme[8];
    int port;

    url_parse(url, scheme, sizeof(scheme), host, sizeof(host), &port, path, sizeof(path));
    int len = snprintf(buf, HTTP_DEFAULT_BUF_SIZE,
                "POST %s HTTP/1.1\r\n"
                "Host: %s\r\n"
                "Content-type: text/html\r\n"
                "Content-length: %d\r\n\r\n"
                , path, host, content_len);

    if (len >= HTTP_DEFAULT_BUF_SIZE) {
        hal_log_err("buf(%d) is too small for POST header(%d)", HTTP_DEFAULT_BUF_SIZE, len);
        return -1;
    }

    hal_log_debug("POST header:\n%s", buf);

    int ret = network->write(network, (uint8_t *)buf, len, HTTP_DEFAULT_TIMEOUT);
    if (ret != len) {
        hal_log_err("send http POST header fail, ret(%d), want(%d)", ret, len);
        return -1;
    }

    return 0;
}

static int _http_send_get_header(network_t *network, char *buf, const char *url, int offset, int size)
{
    char host[128], path[256], scheme[8];
    int port;

    url_parse(url, scheme, sizeof(scheme), host, sizeof(host), &port, path, sizeof(path));
    int len = snprintf(buf, HTTP_DEFAULT_BUF_SIZE,
                "GET %s HTTP/1.1\r\n"
                "Host: %s\r\n"
                //"Accept: application/json;text/html,application/xml;charset=UTF-8\r\n"
                "Accept: text/html,application/xhtml+xml,application/xml;q=0.9,image/avif,image/webp,image/apng,*/*;q=0.8,application/signed-exchange;v=b3;q=0.7\r\n"
                "Accept-Encoding: \r\n"
                , path, host);

    if (offset >= 0) {
        if (size > 0) {
            len += snprintf(buf + len, HTTP_DEFAULT_BUF_SIZE - len, "Range: bytes=%d-%d\r\n", offset, offset + size - 1);
        } else {
            len += snprintf(buf + len, HTTP_DEFAULT_BUF_SIZE - len, "Range: bytes=%d-\r\n", offset);
        }
    }

    len += snprintf(buf + len, HTTP_DEFAULT_BUF_SIZE - len, "\r\n");

    if (len >= HTTP_DEFAULT_BUF_SIZE) {
        hal_log_err("buf(%d) is too small for GET header(%d)", HTTP_DEFAULT_BUF_SIZE, len);
        return -1;
    }

    hal_log_debug("GET header:\n%s", buf);

    int ret = network->write(network, (uint8_t *)buf, len, HTTP_DEFAULT_TIMEOUT);
    if (ret != len) {
        hal_log_err("send http GET header fail, ret(%d), want(%d)", ret, len);
        return -1;
    }

    return 0;
}

#if 0

static int _http_recv_response(network_t *network, char *buf, char **data_ptr, int *data_len)
{
    int len = 0;
    char *end_ptr;
    do {
        int ret = network->read(network, (uint8_t *)buf + len, HTTP_DEFAULT_BUF_SIZE - len, HTTP_DEFAULT_TIMEOUT);
        if (ret <= 0) {
            hal_log_err("http read err or timeout, ret(%d)", ret);
            return -1;
        }
        len += ret;
        buf[len] = 0;
        hal_log_debug("recv:\n%s", buf);
        end_ptr = strstr(buf, "\r\n\r\n");
    } while ((end_ptr == NULL) && (len < HTTP_DEFAULT_BUF_SIZE));

    // while (1) {
    //     if (len >= HTTP_DEFAULT_BUF_SIZE - 1) {
    //         hal_log_err("header too large");
    //         return -1;
    //     }
    //     int ret = network->read(network, (uint8_t *)buf + len, HTTP_DEFAULT_BUF_SIZE - len, HTTP_DEFAULT_TIMEOUT);
    //     if (ret <= 0) {
    //         hal_log_err("http read err or timeout, ret(%d)", ret);
    //         return -1;
    //     }
    //     len += ret;
    //     buf[len] = 0;
    //     hal_log_debug("recv:\n%s", buf);
    //     end_ptr = strstr(buf, "\r\n\r\n");
    //     if (end_ptr) {
    //         // break;
    //     }
    // }
    // hal_log_debug("recv:\n%s", buf);

    if (end_ptr == NULL) {
        hal_log_err("recv header err, not find \\r\\n\\r\\n");
        return -1;
    }

    *end_ptr = 0;

    int response_code = atoi(buf + 9);
    hal_log_debug("Response code %d", response_code);

    if (response_code < 200 || response_code >= 300)
        return -1;

    if (data_ptr) {
        *data_ptr = end_ptr + 4;
        *data_len = len - (*data_ptr - buf);
    }

    return 0;
}

#else
#include <stdbool.h>

static int _http_recv_response(network_t *network, char *buf, char **data_ptr, int *data_len)
{
    int len = 0;
    int ret;
    char *end_ptr = NULL;

    int content_length = -1;
    bool connection_close = false;
    bool chunked = false;

    while (1) {
        if (len >= HTTP_DEFAULT_BUF_SIZE - 1) {
            hal_log_err("header too large");
            return -1;
        }

        ret = network->read(network,
                            (uint8_t *)buf + len,
                            HTTP_DEFAULT_BUF_SIZE - len - 1,
                            HTTP_DEFAULT_TIMEOUT);

        if (ret <= 0) {
            hal_log_err("http read header failed ret=%d", ret);
            return -1;
        }

        len += ret;

        buf[len] = 0;

        end_ptr = strstr(buf, "\r\n\r\n");
        if (end_ptr) {
            break;
        }
    }

    hal_log_debug("recv(%d) header:\n%s", ret, buf);

    // 状态码
    int response_code = atoi(buf + 9);

    hal_log_debug("response code=%d", response_code);

    if (response_code < 200 || response_code >= 300) {
        return -1;
    }

    /*
    * 3. 解析Content-Length
    */
    char *ptr;

    ptr = strcasestr(buf, "Content-Length:");
    if (ptr) {
        content_length = atoi(ptr + strlen("Content-Length:"));
    }

    /*
    * 4. 解析Connection
    */
    ptr = strcasestr(buf, "Connection:");
    if (ptr && strcasestr(ptr, "close")) {
        connection_close = true;
    }

    /*
    * 4.1 解析Transfer-Encoding: chunked
    */
    ptr = strcasestr(buf, "Transfer-Encoding:");
    if (ptr && strcasestr(ptr, "chunked")) {
        chunked = true;
    }

    /*
    * Header结束位置
    */
    char *body_ptr = end_ptr + 4;

    /*
    * 已收到的body长度
    */
    int body_len = len - (body_ptr - buf);

    hal_log_debug("content_length=%d", content_length);
    hal_log_debug("already body_len=%d", body_len);


    /*
    * 5. Content-Length模式
    */
    if(content_length >= 0) {
        if (content_length > HTTP_DEFAULT_BUF_SIZE - (body_ptr - buf) - 1) {
            hal_log_err("body too large");
            return -1;
        }

        while (body_len < content_length) {
            ret = network->read(network, (uint8_t *)body_ptr + body_len, content_length - body_len, HTTP_DEFAULT_TIMEOUT);
            if (ret <= 0) {
                hal_log_err("read body failed ret = %d", ret);
                return -1;
            }
            body_len += ret;
        }
        body_ptr[body_len] = 0;

        hal_log_debug("recv body:\n%s", body_ptr);

        if (data_ptr) {
            *data_ptr = body_ptr;
        }

        if (data_len) {
            *data_len = body_len;
        }
        return 0;
    }


    /*
    * 6. Connection: close 模式
    *    HTTP/1.0 默认或显式 Connection: close 都属于此模式。
    *    body 长度未知，唯一可靠的"结束"信号是 TCP EOF（ret == 0）。
    *    考虑到底层 read 在不同实现下：
    *      - ret == 0：对端正常关闭
    *      - ret  < 0：可能是 socket 错误，也可能仅是接收超时
    *    对端发完 body 后未必立刻 close，因此 read 超时不应丢弃已读到的 body。
    *    策略：一旦超时/出错且已经读到过任何 body 数据，视为传输结束；
    *          否则（一字节都没收到）才认为真正失败。
    */
    if (connection_close) {

        while (1) {

            if ((body_ptr - buf) + body_len >= HTTP_DEFAULT_BUF_SIZE - 1) {
                hal_log_err("body buffer full");
                return -1;
            }

            ret = network->read(network,
                                (uint8_t *)body_ptr + body_len,
                                HTTP_DEFAULT_BUF_SIZE -
                                (body_ptr - buf) -
                                body_len - 1,
                                HTTP_DEFAULT_TIMEOUT);

            if (ret > 0) {
                body_len += ret;
            } else if (ret == 0) {
                /* TCP EOF：HTTP 传输正常结束 */
                break;
            } else {
                /* 超时或错误：若已经读到过数据，认为传输结束（兼容服务器
                 * 发完后延迟 close 的场景）；否则视为失败。 */
                if (body_len > 0) {
                    hal_log_warn("read return %d, treat as end (got %d bytes)", ret, body_len);
                    break;
                }
                hal_log_err("read body failed ret=%d", ret);
                return -1;
            }
        }

        body_ptr[body_len] = 0;

        hal_log_debug("recv body(close):\n%s", body_ptr);

        if (data_ptr) {
            *data_ptr = body_ptr;
        }

        if (data_len) {
            *data_len = body_len;
        }

        return 0;
    }


    /*
    * 6.5 Transfer-Encoding: chunked 模式
    *     在 body 区域原地解码：read_ptr 用于消费已收到的原始数据，
    *     write_ptr 用于紧凑写入解码后的 body 数据；不足时从网络补读到 read_ptr。
    */
    if (chunked) {

        int buf_cap = HTTP_DEFAULT_BUF_SIZE - (int)(body_ptr - buf) - 1;

        /* 缓冲区可用区间：[body_ptr, body_ptr + buf_cap)
         * 已收到的原始数据：[body_ptr, body_ptr + body_len)
         * read_off：原始数据消费偏移
         * write_off：解码后写入偏移
         * raw_end：原始数据当前末尾偏移（之后从网络补读追加到此处）
         */
        int read_off  = 0;
        int write_off = 0;
        int raw_end   = body_len;

        /* helper 宏：保证 [read_off, raw_end) 至少有 need 字节可读，
         * 否则从网络补读到 body_ptr + raw_end 处。
         * 注意：补读不能越过 buf_cap，否则缓冲区溢出。
         */
        #define ENSURE_AVAILABLE(need)                                                  \
            do {                                                                        \
                while ((raw_end - read_off) < (need)) {                                 \
                    if (raw_end >= buf_cap) {                                           \
                        hal_log_err("chunked buffer full");                             \
                        return -1;                                                      \
                    }                                                                   \
                    int _r = network->read(network,                                     \
                                           (uint8_t *)body_ptr + raw_end,               \
                                           buf_cap - raw_end,                           \
                                           HTTP_DEFAULT_TIMEOUT);                       \
                    if (_r <= 0) {                                                      \
                        hal_log_err("chunked read failed ret=%d", _r);                  \
                        return -1;                                                      \
                    }                                                                   \
                    raw_end += _r;                                                      \
                }                                                                       \
            } while (0)

        while (1) {
            /* 1) 读取一行 chunk-size（以 \r\n 结尾，可能带 ;chunk-ext） */
            int line_start = read_off;
            int line_end = -1;
            while (1) {
                ENSURE_AVAILABLE(1);
                if (body_ptr[read_off] == '\r') {
                    /* 期望随后是 \n */
                    ENSURE_AVAILABLE(2);
                    if (body_ptr[read_off + 1] == '\n') {
                        line_end = read_off;
                        read_off += 2;
                        break;
                    }
                }
                read_off++;
            }

            /* 解析十六进制 chunk-size，截断 chunk-extension */
            char size_buf[24];
            int line_len = line_end - line_start;
            if (line_len <= 0 || line_len >= (int)sizeof(size_buf)) {
                hal_log_err("invalid chunk size line len=%d", line_len);
                return -1;
            }
            memcpy(size_buf, body_ptr + line_start, line_len);
            size_buf[line_len] = 0;
            for (int i = 0; i < line_len; ++i) {
                if (size_buf[i] == ';' || size_buf[i] == ' ' || size_buf[i] == '\t') {
                    size_buf[i] = 0;
                    break;
                }
            }
            int chunk_size = (int)strtol(size_buf, NULL, 16);
            hal_log_debug("chunk size=%d", chunk_size);

            if (chunk_size < 0) {
                hal_log_err("invalid chunk size=%d", chunk_size);
                return -1;
            }

            /* 2) chunk_size == 0 表示结束块，后面可能跟 trailer + \r\n，简单跳过到最后的空行 */
            if (chunk_size == 0) {
                /* 读取并丢弃 trailer 直到遇到空行 \r\n\r\n 形式（即一个空行） */
                while (1) {
                    int t_start = read_off;
                    int t_end = -1;
                    while (1) {
                        ENSURE_AVAILABLE(1);
                        if (body_ptr[read_off] == '\r') {
                            ENSURE_AVAILABLE(2);
                            if (body_ptr[read_off + 1] == '\n') {
                                t_end = read_off;
                                read_off += 2;
                                break;
                            }
                        }
                        read_off++;
                    }
                    if (t_end == t_start) {
                        /* 空行，结束 */
                        break;
                    }
                    /* 否则是 trailer 行，丢弃 */
                }
                break;
            }

            /* 3) 把 chunk 数据搬运到 write_off 处 */
            int remain = chunk_size;
            if (write_off + chunk_size > buf_cap) {
                hal_log_err("chunked body too large");
                return -1;
            }

            while (remain > 0) {
                ENSURE_AVAILABLE(1);
                int avail = raw_end - read_off;
                int copy_len = avail < remain ? avail : remain;
                /* 由于 read_off >= write_off 始终成立（解码后的总是 <= 原始数据），
                 * memmove 是安全的，使用 memmove 防御性更强 */
                memmove(body_ptr + write_off, body_ptr + read_off, copy_len);
                read_off  += copy_len;
                write_off += copy_len;
                remain    -= copy_len;
            }

            /* 4) 跳过 chunk 数据后的 \r\n */
            ENSURE_AVAILABLE(2);
            if (body_ptr[read_off] != '\r' || body_ptr[read_off + 1] != '\n') {
                hal_log_err("invalid chunk trailer");
                return -1;
            }
            read_off += 2;
        }

        #undef ENSURE_AVAILABLE

        body_len = write_off;
        body_ptr[body_len] = 0;

        hal_log_debug("recv body(chunked) len=%d", body_len);

        if (data_ptr) {
            *data_ptr = body_ptr;
        }

        if (data_len) {
            *data_len = body_len;
        }

        return 0;
    }


    /*
    * 7. 未声明任何分帧模式
    *    按 RFC 7230 §3.3.3，没有 Content-Length 也没有 chunked 时，
    *    响应 body 的长度由"连接关闭"来界定（HTTP/1.0 默认行为）。
    *    因此按 Connection: close 模式处理。
    */
    hal_log_warn("no length/chunked/close header, fallback to read-until-eof");

    while (1) {

        if ((body_ptr - buf) + body_len >= HTTP_DEFAULT_BUF_SIZE - 1) {
            hal_log_err("body buffer full");
            return -1;
        }

        ret = network->read(network,
                            (uint8_t *)body_ptr + body_len,
                            HTTP_DEFAULT_BUF_SIZE -
                            (body_ptr - buf) -
                            body_len - 1,
                            HTTP_DEFAULT_TIMEOUT);

        if (ret > 0) {
            body_len += ret;
        } else if (ret == 0) {
            break;
        } else {
            if (body_len > 0) {
                hal_log_warn("read return %d, treat as end (got %d bytes)", ret, body_len);
                break;
            }
            hal_log_err("read body failed ret=%d", ret);
            return -1;
        }
    }

    body_ptr[body_len] = 0;

    hal_log_debug("recv body(fallback):\n%s", body_ptr);

    if (data_ptr) {
        *data_ptr = body_ptr;
    }

    if (data_len) {
        *data_len = body_len;
    }

    return 0;

}

#endif

int hal_http_upload(const char *url, int opt_port, int content_length, hal_http_send_cb_t send_cb, void *param)
{
    network_t *network = _http_connect(url, opt_port);
    if (network == NULL)
        return -1;

    int ret = -1;

    char *buf = (char *)malloc(HTTP_DEFAULT_BUF_SIZE + 1);
    if (buf == NULL) {
        hal_log_err("mem oob, http buf(%d)", HTTP_DEFAULT_BUF_SIZE);
        goto exit;
    }

    ret = _http_send_post_header(network, buf, url, content_length);
    if (ret != 0)
        goto exit;

    int offset = 0;
    while (1) {
        int len = send_cb(param, (uint8_t *)buf, HTTP_DEFAULT_BUF_SIZE, offset);
        if (len <= 0)
            break;

        ret = network->write(network, (uint8_t *)buf, len, HTTP_DEFAULT_TIMEOUT);
        if (ret != len) {
            hal_log_err("send data err, ret(%d), want(%d)", ret, len);
            ret = -1;
            goto exit;
        }
        offset += len;
        if (offset >= content_length) {
            hal_log_warn("offset(%d) >= content_length(%d)", offset, content_length);
        }
    }

    ret = _http_recv_response(network, buf, NULL, NULL);

exit:
    free(buf);
    network->disconnect(network);
    network_delete(network);
    return ret;
}

int hal_http_download(const char *url, int opt_port, int offset, int size, hal_http_recv_cb_t recv_cb, void *param)
{
    network_t *network = _http_connect(url, opt_port);
    if (network == NULL)
        return -1;

    int ret = -1;

    char *buf = (char *)malloc(HTTP_DEFAULT_BUF_SIZE + 1);
    if (buf == NULL) {
        hal_log_err("mem oob, http buf(%d)", HTTP_DEFAULT_BUF_SIZE);
        goto exit;
    }

    ret = _http_send_get_header(network, buf, url, offset, size);
    if (ret != 0)
        goto exit;

    char *data_ptr;
    int len;
    ret = _http_recv_response(network, buf, &data_ptr, &len);
    if (ret != 0)
        goto exit;

    char *tmp_ptr = strstr(buf, CONTENT_LENGTH);
    if (tmp_ptr == NULL) {
        hal_log_err("not find radical Content-Length");
        ret = -1;
        goto exit;
    }
    int content_len = atoi(tmp_ptr + sizeof(CONTENT_LENGTH) - 1);
    if (size > 0 && content_len + offset != size) {
        hal_log_err("recv Content-Length(%d) offset(%d) not match want(%d)", content_len, offset, size);
        ret = -1;
        goto exit;
    }
    hal_log_debug("content_len = %d", content_len);

    if (offset >= 0) {
        tmp_ptr = strstr(buf, CONTENT_RANGE);
        if (tmp_ptr == NULL) {
            hal_log_err("not find radical Content-Range, when offset(%d)", offset);
            ret = -1;
            goto exit;
        }
        int range_start = atoi(tmp_ptr + sizeof(CONTENT_RANGE) - 1);
        if (range_start != offset) {
            hal_log_err("recv Content-Range(%d) not match want(%d)", range_start, offset);
            ret = -1;
            goto exit;
        }
    }

    size = content_len;
    if (offset < 0)
        offset = 0;

    int user_ret = 0;
    if (len > 0) {
        user_ret = recv_cb(param, (uint8_t *)data_ptr, len, offset, content_len);
        if (user_ret != 0) {
            hal_log_err(" recv_cb error, exit download!");
            ret = -1;
            goto exit;
        }
        offset += len;
        size -= len;
    }

    while (!user_ret && size > 0) {
        ret = network->read(network, (uint8_t *)buf, HTTP_DEFAULT_BUF_SIZE, HTTP_DEFAULT_TIMEOUT*3); //try 15s to read
        if (ret <= 0) {
            //if (ret == 0) continue;
            hal_log_debug("network read ret(%d), break", ret);
            ret = -1;
            goto exit;
        }
        user_ret = recv_cb(param, (uint8_t *)buf, ret, offset, content_len);
        if (user_ret != 0) {
            hal_log_err(" recv_cb error, exit download!");
            ret = -1;
            goto exit;
        }
        offset += ret;
        size -= ret;
    };

    ret = 0;

exit:
    free(buf);
    network->disconnect(network);
    network_delete(network);
    return ret;
}

// 新增：自定义HTTP请求接口的辅助函数
static int _http_send_custom_header(network_t *network, char *buf, const char *method,
                                   const char *url, const char *headers, int content_len)
{
    char host[128], path[256], scheme[8];
    int port;

    url_parse(url, scheme, sizeof(scheme), host, sizeof(host), &port, path, sizeof(path));
    
    // 构建基本的HTTP请求行和Host头
    int len = snprintf(buf, HTTP_DEFAULT_BUF_SIZE,
                "%s %s HTTP/1.1\r\n"
                "Host: %s\r\n"
                , method, path, host);

    // 添加自定义headers（如果提供）
    if (headers && strlen(headers) > 0) {
        len += snprintf(buf + len, HTTP_DEFAULT_BUF_SIZE - len, "%s", headers);
        // 确保headers以\r\n结尾
        if (headers[strlen(headers) - 1] != '\n') {
            len += snprintf(buf + len, HTTP_DEFAULT_BUF_SIZE - len, "\r\n");
        }
    }

    // 如果是POST/PUT等方法且有content_len，添加Content-Length头
    if (content_len > 0) {
        len += snprintf(buf + len, HTTP_DEFAULT_BUF_SIZE - len,
                       "Content-Length: %d\r\n", content_len);
    }

    // 添加结束的空行
    len += snprintf(buf + len, HTTP_DEFAULT_BUF_SIZE - len, "\r\n");

    if (len >= HTTP_DEFAULT_BUF_SIZE) {
        hal_log_err("buf(%d) is too small for %s header(%d)", HTTP_DEFAULT_BUF_SIZE, method, len);
        return -1;
    }

    hal_log_debug("%s header:\n%s", method, buf);

    int ret = network->write(network, (uint8_t *)buf, len, HTTP_DEFAULT_TIMEOUT);
    if (ret != len) {
        hal_log_err("send http %s header fail, ret(%d), want(%d)", method, ret, len);
        return -1;
    }

    return 0;
}

// 新增：通用HTTP请求接口
int hal_http_request(const char *method, const char *url, int opt_port,
                    const char *headers, const char *body, int body_len,
                    hal_http_recv_cb_t recv_cb, void *param)
{
    if (!method || !url) {
        hal_log_err("invalid parameters: method or url is NULL");
        return -1;
    }

    network_t *network = _http_connect(url, opt_port);
    if (network == NULL)
        return -1;

    int ret = -1;

    char *buf = (char *)malloc(HTTP_DEFAULT_BUF_SIZE + 1);
    if (buf == NULL) {
        hal_log_err("mem oob, http buf(%d)", HTTP_DEFAULT_BUF_SIZE);
        goto exit;
    }

    // 发送HTTP请求头
    int req_content_len = (body && body_len > 0) ? body_len : 0;
    ret = _http_send_custom_header(network, buf, method, url, headers, req_content_len);
    if (ret != 0)
        goto exit;

    // 如果有请求体，发送请求体数据
    if (body && body_len > 0) {
        ret = network->write(network, (uint8_t *)body, body_len, HTTP_DEFAULT_TIMEOUT);
        if (ret != body_len) {
            hal_log_err("send body data err, ret(%d), want(%d)", ret, body_len);
            ret = -1;
            goto exit;
        }
    }

    /*
    * 接收并解析整个响应：_http_recv_response 已根据响应头自动选择
    *   - Content-Length      ：读满指定长度后返回
    *   - Transfer-Encoding   : chunked：解码后紧凑放入 buf
    *   - Connection: close   ：读到 TCP EOF 才返回
    * 返回时 data_ptr/len 已是完整 body。
    */
    char *data_ptr = NULL;
    int len = 0;
    ret = _http_recv_response(network, buf, &data_ptr, &len);
    if (ret != 0)
        goto exit;

    /* 没有回调函数时直接成功返回 */
    if (recv_cb == NULL) {
        ret = 0;
        goto exit;
    }

    /*
    * 将完整 body 一次性回调给上层。
    * 回调 total 字段约定为 body 总长度（== len）。
    */
    if (len > 0) {
        int user_ret = recv_cb(param, (uint8_t *)data_ptr, len, 0, len);
        if (user_ret != 0) {
            hal_log_err("recv_cb error, exit request");
            ret = -1;
            goto exit;
        }
    }

    ret = 0;

exit:
    free(buf);
    network->disconnect(network);
    network_delete(network);
    return ret;
}

// 新增：简化的GET请求接口
int hal_http_get(const char *url, int opt_port, const char *headers,
                hal_http_recv_cb_t recv_cb, void *param)
{
    return hal_http_request("GET", url, opt_port, headers, NULL, 0, recv_cb, param);
}

// 新增：简化的POST请求接口
int hal_http_post(const char *url, int opt_port, const char *headers,
                 const char *body, int body_len, hal_http_recv_cb_t recv_cb, void *param)
{
    return hal_http_request("POST", url, opt_port, headers, body, body_len, recv_cb, param);
}
