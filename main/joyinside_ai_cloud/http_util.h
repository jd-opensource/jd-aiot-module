#ifndef HTTP_UTIL_H
#define HTTP_UTIL_H

// 基于 esp-idf 官方 esp_http_client 的下载/POST 小工具(替代自撸 hal_http)。
// 回调签名与旧 hal_http_recv_cb 完全一致, 方便原地替换现有 recv_cb。
typedef int (*http_util_recv_cb_t)(void *param, unsigned char *buf, int len, int offset, int content_length);

// GET 流式下载: range_start=0 整取; >0 用 Range 断点续传(强校验 206)。每读到一块回调一次 cb
//   (cb 返回非 0 则中止)。返回 0=下完(EOF 且数据完整); <0=连接/读错误/回调中止。
int http_util_download(const char *url, long range_start, http_util_recv_cb_t cb, void *param);

// POST: headers 为 "K: V\r\nK2: V2\r\n" 形式的多行头串(可为 NULL); body/body_len 为请求体。
//   读完整响应体后**一次性**喂 cb(offset=0, content_length=总长), 与旧 hal_http_post 行为一致
//   (小 JSON 响应, cb 内可直接整体解析)。返回 0=HTTP 2xx(cb 结果不影响返回值); <0=连接/HTTP 错误。
int http_util_post(const char *url, const char *headers, const char *body, int body_len,
                   http_util_recv_cb_t cb, void *param);

#endif
