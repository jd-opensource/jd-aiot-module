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

/* 日志模块标签。 */
static const char *TAG = "iot_resource";

/* 单次文件下载的写入和摘要上下文。 */
typedef struct
{
    int file_fd;                    /* 目标文件描述符。 */
    int file_size;                  /* 预期文件字节数。 */
    int download_size;              /* 已下载字节数。 */
    mbedtls_md5_context md5_ctx;    /* MD5 计算上下文。 */
    bool md5_initialized;           /* MD5 上下文是否已初始化。 */
} download_ctx_t;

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
    /* 当前文件下载上下文。 */
    download_ctx_t *ctx = (download_ctx_t *)param;
    /* 下载上下文为空，或目标文件未打开。 */
    if (!ctx || ctx->file_fd < 0)
    {
        return -1;
    }

    /* 预期文件大小与 HTTP 内容总长度不一致。 */
    if (ctx->file_size != content_length)
    {
        joyinside_log_err(TAG, "file size mismatch: expect %d, got %d", ctx->file_size, content_length);
        return -1;
    }

    /* 无法定位到当前分片偏移。 */
    if (lseek(ctx->file_fd, offset, SEEK_SET) < 0)
    {
        joyinside_log_err(TAG, "lseek fail");
        return -1;
    }

    /* 实际写入的分片字节数。 */
    ssize_t wr = write(ctx->file_fd, buf, len);
    /* 实际写入字节数与分片长度不一致。 */
    if (wr != len)
    {
        joyinside_log_err(TAG, "write fail: ret=%d want=%d", (int)wr, len);
        return -1;
    }

    /* 已启用 MD5 校验。 */
    if (ctx->md5_initialized)
    {
        mbedtls_md5_update(&ctx->md5_ctx, buf, len);
    }
    ctx->download_size += len;

    /* 当前分片写入后的下载进度百分比。 */
    int progress = (offset + len) * 100 / content_length;
    /* 当前分片写入前的下载进度百分比。 */
    int previous = offset * 100 / content_length;
    /* 下载已完成，或进度跨越新的 10% 区间。 */
    if (progress == 100 || progress / 10 != previous / 10)
    {
        joyinside_log_info(TAG, "download progress %d%% (%d/%d bytes)",
                           progress, offset + len, content_length);
    }
    return 0;
}

/**
 * @brief 删除指定文件，并区分已删除、不存在和失败。
 * @param[in] file_path 待删除文件的绝对路径。
 * @return 已删除返回 1，不存在返回 0，失败返回 -1。
 */
int spiffs_delete_if_exist(const char *file_path)
{
    /* 文件状态信息。 */
    struct stat st;
    /* 文件路径为空。 */
    if (file_path == NULL)
    {
        return -1;
    }

    /* 指定文件存在。 */
    if (stat(file_path, &st) == 0)
    {
        /* 文件删除成功。 */
        if (unlink(file_path) == 0)
        {
            joyinside_log_info(TAG, "Deleted file: %s", file_path);
            return 1;
        }
        joyinside_log_err(TAG, "Failed to delete file: %s", file_path);
        return -1;
    }
    joyinside_log_info(TAG, "File not exist: %s", file_path);
    return 0;
}

/**
 * @brief 同步下载文件，并在提供 32 字符摘要时校验 MD5。
 * @param[in] url 固件源 URL。
 * @param[in] file_path 目标文件路径。
 * @param[in] file_size 预期文件字节数。
 * @param[in] md5 预期 MD5 字符串。
 * @return 成功返回 0，参数、打开、下载、大小或校验失败返回 -1。
 */
int file_download(const char *url, const char *file_path, int file_size, const char *md5)
{
    /* URL、目标路径或 MD5 参数为空。 */
    if (url == NULL || file_path == NULL || md5 == NULL)
    {
        joyinside_log_err(TAG, "Invalid param");
        return -1;
    }

    /* 当前同步文件下载上下文。 */
    download_ctx_t ctx =
    {
        0
    };
    ctx.file_size = file_size;
    ctx.download_size = 0;

    ctx.file_fd = open(file_path, O_CREAT | O_RDWR | O_TRUNC, S_IRUSR | S_IWUSR);
    /* 目标文件打开失败。 */
    if (ctx.file_fd < 0)
    {
        joyinside_log_err(TAG, "open file(%s) fail", file_path);
        return -1;
    }

    /* MD5 字符串长度为 32，需要执行摘要校验。 */
    if (strlen(md5) == 32)
    {
        mbedtls_md5_init(&ctx.md5_ctx);
        mbedtls_md5_starts(&ctx.md5_ctx);
        ctx.md5_initialized = true;
    }

    /* HTTP 下载结果。 */
    int ret = http_util_download(url, 0, download_recv_cb, &ctx);
    /* HTTP 下载失败。 */
    if (ret != 0)
    {
        joyinside_log_err(TAG, "http download fail");
        goto exit;
    }

    /* 已启用 MD5 校验。 */
    if (ctx.md5_initialized)
    {
        /* 下载内容的二进制 MD5 摘要。 */
        unsigned char digest[16];
        /* 下载内容的十六进制 MD5 字符串。 */
        char md5_str[33] =
        {
            0
        };
        mbedtls_md5_finish(&ctx.md5_ctx, digest);
        /* i 为摘要字节索引，用于逐字节生成十六进制摘要。 */
        for (int i = 0; i < 16; i++)
        {
            snprintf(md5_str + (i * 2), sizeof(md5_str) - (i * 2), "%02x", digest[i]);
        }
        /* 预期摘要与实际摘要不一致。 */
        if (strcasecmp(md5, md5_str) != 0)
        {
            joyinside_log_err(TAG, "MD5 mismatch: expect(%s) actual(%s)", md5, md5_str);
            ret = -1;
            goto exit;
        }
    }

    ret = 0;
    joyinside_log_info(TAG, "download success %s", file_path);

exit:
    /* MD5 上下文已初始化，需要释放。 */
    if (ctx.md5_initialized)
    {
        mbedtls_md5_free(&ctx.md5_ctx);
    }
    fsync(ctx.file_fd);
    close(ctx.file_fd);
    return ret;
}
