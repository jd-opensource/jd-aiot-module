#include "iot_resource.h"

#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>

#include "joyinside_log.h"
#include "mbedtls/md5.h"

#include "http_util.h"

/* ======================== iot_resource 框架卡 ========================
 * 职责：外部主机固件的文件级操作——同步下载到指定路径（可选校验 MD5）、删除旧文件。
 *
 *   来源（入口 1）                       关键链路（本文件）                  去向（出口 2）
 * ① iot_msg 的 OTA 作业 ─► file_download ─► http_util_download ─► download_recv_cb ─► 写文件
 *                                                    └─► download_verify_md5 ─► 校验结果
 *                        └─► spiffs_delete_if_exist ─► unlink ─► 删掉旧镜像
 *
 * 时序：建文件 ─► 按需起 MD5 ─► 分片落盘（定位/写/摘要/进度）─► 校验摘要 ─► 落盘关闭
 * 文件职责：HTTP 协议在 components/net/http_util | 下载后的 OTA 流程在 iot_xmodem_ota.c
 * =================================================================== */

/* MD5 摘要固定 16 字节，转成十六进制加结尾共 33 字节。 */
#define MD5_DIGEST_BYTES                  16
#define MD5_HEX_MAX_LEN                   33
/* 进度日志的分段粒度：每跨过 10% 打一条。 */
#define PROGRESS_LOG_STEP_PCT             10
/* 百分比换算的满值。 */
#define PROGRESS_FULL_PCT                 100

/* 日志模块标签。 */
static const char *TAG = "iot_resource";

/* 单次文件下载的写入和摘要上下文。 */
typedef struct
{
    int                  file_fd;         /* 目标文件描述符。 */
    int                  file_size;       /* 预期文件字节数。 */
    mbedtls_md5_context  md5_ctx;         /* MD5 计算上下文。 */
    bool                 md5_initialized; /* MD5 上下文是否已初始化。 */
} download_ctx_t;

/* ---------------------------- 工具小动作 ---------------------------- */

/* 把分片写到文件对应偏移；定位或写入失败返回 -1。 */
static int download_write_chunk(download_ctx_t *ctx, const unsigned char *buf, int len, int offset)
{
    /* 前置条件：定位不到分片偏移。 */
    if (lseek(ctx->file_fd, offset, SEEK_SET) < 0)
    {
        joyinside_log_err(TAG, "lseek fail");
        return -1;
    }

    /* wr 是实际写入的字节数。 */
    ssize_t wr = write(ctx->file_fd, buf, len);

    /* 前置条件：没写满，说明存储出问题。 */
    if (wr != len)
    {
        joyinside_log_err(TAG, "write fail: ret=%d want=%d", (int)wr, len);
        return -1;
    }
    return 0;
}

/* 摘要已启用时把分片累计进去。 */
static void download_update_md5(download_ctx_t *ctx, const unsigned char *buf, int len)
{
    if (ctx->md5_initialized)
    {
        mbedtls_md5_update(&ctx->md5_ctx, buf, len);
    }
}

/* 下载完成或跨过新的 10% 区间时打一条进度日志。 */
static void download_log_progress(int offset, int len, int content_length)
{
    /* progress 是写完这一片后的百分比，previous 是写之前的百分比。 */
    int progress = (offset + len) * PROGRESS_FULL_PCT / content_length;
    int previous = offset * PROGRESS_FULL_PCT / content_length;

    if (progress == PROGRESS_FULL_PCT || progress / PROGRESS_LOG_STEP_PCT != previous / PROGRESS_LOG_STEP_PCT)
    {
        joyinside_log_info(TAG, "download progress %d%% (%d/%d bytes)",
                           progress, offset + len, content_length);
    }
}

/* 建目标文件；打不开时返回 -1。 */
static int download_open_target(download_ctx_t *ctx, const char *file_path, int file_size)
{
    ctx->file_size = file_size;
    ctx->file_fd = open(file_path, O_CREAT | O_RDWR | O_TRUNC, S_IRUSR | S_IWUSR);

    /* 前置条件：目标文件打不开。 */
    if (ctx->file_fd < 0)
    {
        joyinside_log_err(TAG, "open file(%s) fail", file_path);
        return -1;
    }
    return 0;
}

/* MD5 字符串长度为 32 时启用摘要校验，其余长度不校验。 */
static void download_init_md5(download_ctx_t *ctx, const char *md5)
{
    if (strlen(md5) != 32)
    {
        return;
    }
    mbedtls_md5_init(&ctx->md5_ctx);
    mbedtls_md5_starts(&ctx->md5_ctx);
    ctx->md5_initialized = true;
}

/* 下载收尾：释放摘要上下文，把数据刷到存储并关闭文件。 */
static void download_finish(download_ctx_t *ctx)
{
    if (ctx->md5_initialized)
    {
        mbedtls_md5_free(&ctx->md5_ctx);
    }
    fsync(ctx->file_fd);
    close(ctx->file_fd);
}

/* 摘要启用时算出十六进制 MD5 与预期比对；不一致返回 -1。 */
static int download_verify_md5(download_ctx_t *ctx, const char *md5)
{
    /* digest 是下载内容的二进制 MD5 摘要。 */
    unsigned char digest[MD5_DIGEST_BYTES];
    /* md5_str 是下载内容的十六进制 MD5 字符串。 */
    char md5_str[MD5_HEX_MAX_LEN] = { 0 };

    /* 前置条件：调用方没要求校验。 */
    if (!ctx->md5_initialized)
    {
        return 0;
    }
    mbedtls_md5_finish(&ctx->md5_ctx, digest);

    /* i 是摘要字节下标，逐字节写成两位十六进制。 */
    for (int i = 0; i < MD5_DIGEST_BYTES; i++)
    {
        snprintf(md5_str + (i * 2), sizeof(md5_str) - (i * 2), "%02x", digest[i]);
    }
    /* 前置条件：算出来的摘要和云端给的预期不一致。 */
    if (strcasecmp(md5, md5_str) != 0)
    {
        joyinside_log_err(TAG, "MD5 mismatch: expect(%s) actual(%s)", md5, md5_str);
        return -1;
    }
    return 0;
}

/* ---------------------------- 业务步骤 ---------------------------- */

/**
 * @brief 接收下载分片，写入指定偏移并累计摘要和进度。
 * @param[in,out] param 文件下载上下文。
 * @param[in] buf 下载分片数据。
 * @param[in] len 下载分片长度。
 * @param[in] offset 分片在文件中的偏移。
 * @param[in] content_length HTTP 内容总长度。
 * @return 成功返回 0，上下文、长度、定位或写入异常返回 -1。
 */
static int download_recv_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    /* ctx 是本轮下载的写入与摘要上下文。 */
    download_ctx_t *ctx = (download_ctx_t *)param;

    /* 前置条件：上下文为空或目标文件没打开。 */
    if (!ctx || ctx->file_fd < 0)
    {
        return -1;
    }
    /* 前置条件：预期大小和 HTTP 内容总长度不一致，镜像不可信。 */
    if (ctx->file_size != content_length)
    {
        joyinside_log_err(TAG, "file size mismatch: expect %d, got %d", ctx->file_size, content_length);
        return -1;
    }

    /* 第 1 步：把分片写到它的偏移上。 */
    if (download_write_chunk(ctx, buf, len, offset) != 0)
    {
        return -1;
    }

    /* 第 2 步：累计摘要，并按进度打日志。 */
    download_update_md5(ctx, buf, len);
    download_log_progress(offset, len, content_length);
    return 0;
}

/* ---------------------------- 对外 API ---------------------------- */

/**
 * @brief 删除指定文件，并区分已删除、不存在和失败。
 * @param[in] file_path 待删除文件的绝对路径。
 * @return 已删除返回 1，不存在返回 0，失败返回 -1。
 */
int spiffs_delete_if_exist(const char *file_path)
{
    /* st 是 stat 填的文件状态，这里只用来判断文件在不在。 */
    struct stat st;

    /* 前置条件：文件路径为空。 */
    if (file_path == NULL)
    {
        return -1;
    }

    /* 前置条件：文件本来就不存在，按"没删到东西"返回。 */
    if (stat(file_path, &st) != 0)
    {
        joyinside_log_info(TAG, "File not exist: %s", file_path);
        return 0;
    }

    if (unlink(file_path) == 0)
    {
        joyinside_log_info(TAG, "Deleted file: %s", file_path);
        return 1;
    }
    joyinside_log_err(TAG, "Failed to delete file: %s", file_path);
    return -1;
}

/* 按 HTTP 结果判定成败：失败原样返回，成功再看摘要；通过才打成功日志。 */
static int download_check_result(download_ctx_t *ctx, int http_ret, const char *md5,
                                 const char *file_path)
{
    /* 前置条件：HTTP 层报错，把它的返回值原样交给调用方。 */
    if (http_ret != 0)
    {
        joyinside_log_err(TAG, "http download fail");
        return http_ret;
    }
    /* 前置条件：摘要对不上，本次下载作废。 */
    if (download_verify_md5(ctx, md5) != 0)
    {
        return -1;
    }
    joyinside_log_info(TAG, "download success %s", file_path);
    return 0;
}

/**
 * @brief 同步下载文件，并在提供 32 字符摘要时校验 MD5。
 * @param[in] url 固件源 URL。
 * @param[in] file_path 目标文件路径。
 * @param[in] file_size 预期文件字节数。
 * @param[in] md5 预期 MD5 字符串。
 * @return 成功返回 0；HTTP 层失败返回其错误码；参数、打开、大小或校验失败返回 -1。
 */
int file_download(const char *url, const char *file_path, int file_size, const char *md5)
{
    /* ctx 是本轮同步下载的写入与摘要上下文。 */
    download_ctx_t ctx =
    {
        0
    };
    /* ret 是本次下载结果，失败时直接沿用 HTTP 层的返回值。 */
    int ret = -1;

    /* 前置条件：URL、目标路径或 MD5 参数为空。 */
    if (url == NULL || file_path == NULL || md5 == NULL)
    {
        joyinside_log_err(TAG, "Invalid param");
        return -1;
    }
    /* 前置条件：目标文件建不出来。 */
    if (download_open_target(&ctx, file_path, file_size) != 0)
    {
        return -1;
    }

    /* 第 1 步：按需启用 MD5 摘要。 */
    download_init_md5(&ctx, md5);

    /* 第 2 步：HTTP 拉完整个文件（分片由 download_recv_cb 落盘），再判定成败。 */
    ret = download_check_result(&ctx, http_util_download(url, 0, download_recv_cb, &ctx), md5, file_path);

    /* 收尾：不管成没成都要释放摘要上下文并关闭文件。 */
    download_finish(&ctx);
    return ret;
}
