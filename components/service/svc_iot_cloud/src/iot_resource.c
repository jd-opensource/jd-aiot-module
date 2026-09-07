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

static const char *TAG = "iot_resource";

typedef struct {
    int file_fd;
    int file_size;
    int download_size;
    mbedtls_md5_context md5_ctx;
    bool md5_initialized;
} download_ctx_t;

/* 接收下载分片，写入指定偏移并累计摘要和进度。 */
static int download_recv_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    download_ctx_t *ctx = (download_ctx_t *)param;
    if (!ctx || ctx->file_fd < 0) {
        return -1;
    }
    if (ctx->file_size != content_length) {
        joyinside_log_err(TAG, "file size mismatch: expect %d, got %d", ctx->file_size, content_length);
        return -1;
    }
    if (lseek(ctx->file_fd, offset, SEEK_SET) < 0) {
        joyinside_log_err(TAG, "lseek fail");
        return -1;
    }
    /* 写入分片并累计摘要、进度。 */
    ssize_t wr = write(ctx->file_fd, buf, len);
    if (wr != len) {
        joyinside_log_err(TAG, "write fail: ret=%d want=%d", (int)wr, len);
        return -1;
    }
    if (ctx->md5_initialized) {
        mbedtls_md5_update(&ctx->md5_ctx, buf, len);
    }
    ctx->download_size += len;
    int progress = (offset + len) * 100 / content_length;
    int previous = offset * 100 / content_length;
    if (progress == 100 || progress / 10 != previous / 10) {
        joyinside_log_info(TAG, "download progress %d%% (%d/%d bytes)",
                           progress, offset + len, content_length);
    }
    return 0;
}

/* 删除指定文件，并区分已删除、不存在和失败。 */
int spiffs_delete_if_exist(const char *file_path)
{
    struct stat st;
    if (file_path == NULL) {
        return -1;
    }
    if (stat(file_path, &st) == 0) {
        if (unlink(file_path) == 0) {
            joyinside_log_info(TAG, "Deleted file: %s", file_path);
            return 1;
        }
        joyinside_log_err(TAG, "Failed to delete file: %s", file_path);
        return -1;
    }
    joyinside_log_info(TAG, "File not exist: %s", file_path);
    return 0;
}

/* 同步下载文件，并在提供 32 字符摘要时校验 MD5。 */
int file_download(const char *url, const char *file_path, int file_size, const char *md5)
{
    if (url == NULL || file_path == NULL || md5 == NULL) {
        joyinside_log_err(TAG, "Invalid param");
        return -1;
    }

    /* 同步下载期间仅借用参数指针。 */
    download_ctx_t ctx = {0};
    ctx.file_size = file_size;
    ctx.download_size = 0;

    ctx.file_fd = open(file_path, O_CREAT | O_RDWR | O_TRUNC, S_IRUSR | S_IWUSR);
    if (ctx.file_fd < 0) {
        joyinside_log_err(TAG, "open file(%s) fail", file_path);
        return -1;
    }

    if (strlen(md5) == 32) {
        mbedtls_md5_init(&ctx.md5_ctx);
        mbedtls_md5_starts(&ctx.md5_ctx);
        ctx.md5_initialized = true;
    }

    /* 执行下载并按需校验 MD5。 */
    int ret = http_util_download(url, 0, download_recv_cb, &ctx);
    if (ret != 0) {
        joyinside_log_err(TAG, "http download fail");
        goto exit;
    }

    if (ctx.md5_initialized) {
        unsigned char digest[16];
        char md5_str[33] = {0};
        mbedtls_md5_finish(&ctx.md5_ctx, digest);
        for (int i = 0; i < 16; i++) {
            snprintf(md5_str + (i * 2), sizeof(md5_str) - (i * 2), "%02x", digest[i]);
        }
        if (strcasecmp(md5, md5_str) != 0) {
            joyinside_log_err(TAG, "MD5 mismatch: expect(%s) actual(%s)", md5, md5_str);
            ret = -1;
            goto exit;
        }
    }

    ret = 0;
    joyinside_log_info(TAG, "download success %s", file_path);

exit:
    /* 释放摘要上下文并落盘关闭文件。 */
    if (ctx.md5_initialized) {
        mbedtls_md5_free(&ctx.md5_ctx);
    }
    fsync(ctx.file_fd);
    close(ctx.file_fd);
    return ret;
}
