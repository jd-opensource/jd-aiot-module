/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include <stdint.h>
#include <string.h>
#include <stdbool.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_spiffs.h"
#include "mbedtls/md5.h"
#include "joyinside_log.h"
#include "hal_http.h"
#include "xmodem.h"
#include "resource_download.h"

typedef struct {
    char *url;
    char *file_name;
    int file_size;
    int download_size;
    int file_fd;
    int last_progress;

    char *md5;
    mbedtls_md5_context md5_ctx;
    bool md5_initialized;
} download_handle_t;

/* 下载进度打印，每提升 10% 打印一次，完成时打印 100% */
static void print_download_progress(int downloaded, int total, int *last_progress)
{
    if (total <= 0) {
        return;
    }

    int percent = (int)((int64_t)downloaded * 100 / total);
    if (percent >= *last_progress + 10 || percent >= 100) {
        printf("download progress: %d%% (%d/%d)\n", percent, downloaded, total);
        *last_progress = percent;
    }
}

static int download_recv_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    download_handle_t *handle = (download_handle_t *)param;

    if (!handle || handle->file_fd < 0) {
        return -1;
    }

    if (handle->file_size != content_length) {
        joyinside_log_err("file size not match, expect(%d), actual(%d)", handle->file_size, content_length);
        return -1;
    }

    // 写文件
    if (lseek(handle->file_fd, offset, SEEK_SET) < 0) {
        joyinside_log_err("lseek fail");
        return -1;
    }

    ssize_t ret = write(handle->file_fd, buf, len);
    if (ret != len) {
        joyinside_log_err("write fail, ret(%d), want(%d)", ret, len);
        return -1;
    }

    if (handle->md5_initialized) {
        mbedtls_md5_update(&handle->md5_ctx, buf, len);
    }

    handle->download_size += len;
    print_download_progress(handle->download_size, content_length, &handle->last_progress);
    return 0;
}

int spiffs_delete_if_exist(const char *file_path)
{
    struct stat st;

    if (file_path == NULL) {
        return -1;
    }


    if (stat(file_path, &st) == 0) {
        if (unlink(file_path) == 0) {
            joyinside_log_info("Deleted file: %s", file_path);
            return 1;
        } else {
            joyinside_log_err("Failed to delete file: %s", file_path);
            return -1;
        }
    }

    joyinside_log_info("File not exist: %s", file_path);
    return 0;
}

int file_download(char *url, char *file_path, int file_size, char *md5, download_progress_cb_t cb, void *user_data)
{
    int ret = -1;
    download_handle_t *handle = NULL;
    if (url == NULL || file_path == NULL || md5 == NULL) {
        joyinside_log_err("Invalid param");
        return -1;
    }    
    
    handle = heap_caps_calloc(1, sizeof(download_handle_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!handle) {
        joyinside_log_err("OOM at alloc download handle.");
        return -1;
    }

    handle->url = strdup(url);
    handle->file_name = strdup(file_path);
    handle->file_size = file_size;
    handle->download_size = 0;
    handle->md5 = strdup(md5);


    if (strlen(md5) == 32) {
        mbedtls_md5_init(&handle->md5_ctx);
        mbedtls_md5_starts(&handle->md5_ctx);
        handle->md5_initialized = true;
    }

    
    handle->file_fd = open(file_path, O_CREAT|O_RDWR|O_TRUNC, S_IRUSR|S_IWUSR);
    if (handle->file_fd < 0) {
        joyinside_log_err("open file(%s) fail", file_path);
        goto exit;
    }    
    ret = hal_http_download(url, 0, -1, -1, download_recv_cb, (void *)handle);
    if (ret != 0) {
        joyinside_log_err("http download fail");
        goto exit;
    }

    if (handle->md5_initialized) {
        unsigned char calculated_md5[16];
        char md5_str[33] = {0};

        mbedtls_md5_finish(&handle->md5_ctx, calculated_md5);
        for (int i = 0; i < 16; i++) {
            sprintf(md5_str + (i * 2), "%02x", calculated_md5[i]);
        }

        if (strcasecmp(md5, md5_str) != 0) {
            joyinside_log_err("MD5 verification failed, expect(%s), actual(%s)", md5, md5_str);
            ret = -1;
            goto exit;
        }
    }

    ret = 0;
    joyinside_log_info("download success %s", file_path);

    if (cb) {
        cb(ret, user_data);
    }
exit:
    if (handle) {
        if (handle->file_fd >= 0) {
            joyinside_log_err("close file fd(%d)", handle->file_fd);
            fsync(handle->file_fd);
            close(handle->file_fd);
        }
        free(handle->url);
        free(handle->file_name);
        free(handle->md5);
        free(handle);
    }
    return ret;
}


/* 简易下载：只根据 URL 下载到指定文件，不校验文件大小与 MD5 */
typedef struct {
    int fd;
    int download_size;
    int last_progress;
} simple_download_ctx_t;

static int simple_download_recv_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    simple_download_ctx_t *ctx = (simple_download_ctx_t *)param;

    if (!ctx || ctx->fd < 0) {
        return -1;
    }

    if (lseek(ctx->fd, offset, SEEK_SET) < 0) {
        joyinside_log_err("lseek fail");
        return -1;
    }

    ssize_t ret = write(ctx->fd, buf, len);
    if (ret != len) {
        joyinside_log_err("write fail, ret(%d), want(%d)", ret, len);
        return -1;
    }

    ctx->download_size += len;
    print_download_progress(ctx->download_size, content_length, &ctx->last_progress);
    return 0;
}

int simple_file_download(char *url, char *file_path)
{
    int ret = -1;
    simple_download_ctx_t ctx = { .fd = -1, .download_size = 0, .last_progress = 0 };

    if (url == NULL || file_path == NULL) {
        joyinside_log_err("Invalid param");
        return -1;
    }

    ctx.fd = open(file_path, O_CREAT | O_RDWR | O_TRUNC, S_IRUSR | S_IWUSR);
    if (ctx.fd < 0) {
        joyinside_log_err("open file(%s) fail", file_path);
        return -1;
    }

    ret = hal_http_download(url, 0, -1, -1, simple_download_recv_cb, (void *)&ctx);

    fsync(ctx.fd);
    close(ctx.fd);

    if (ret != 0) {
        joyinside_log_err("http download fail");
        return -1;
    }

    joyinside_log_info("download success %s", file_path);
    return 0;
}


typedef struct {
    char *url;
    char *file_path;
    int file_size;
    char *md5;
    download_progress_cb_t cb;
    void *user_data;
} download_task_param_t;

static void file_download_task(void *arg)
{
    download_task_param_t *param = (download_task_param_t *)arg;

    int ret = file_download(param->url, param->file_path, param->file_size, param->md5, NULL, NULL);
    if (ret != 0) {
        joyinside_log_err("file_download_task failed, url=%s", param->url);
    }

    if (param->cb) {
        param->cb(ret, param->user_data);
    }

    free(param->url);
    free(param->file_path);
    free(param->md5);
    free(param);
    vTaskDeleteWithCaps(NULL);
}

int file_download_thread(char *url, char *file_path, int file_size, char *md5,
                         download_progress_cb_t cb, void *user_data)
{
    if (url == NULL || file_path == NULL || md5 == NULL) {
        joyinside_log_err("Invalid param");
        return -1;
    }

    download_task_param_t *param = heap_caps_calloc(1, sizeof(download_task_param_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!param) {
        joyinside_log_err("OOM at alloc download task param");
        return -1;
    }

    param->url = strdup(url);
    param->file_path = strdup(file_path);
    param->file_size = file_size;
    param->md5 = strdup(md5);
    param->cb = cb;
    param->user_data = user_data;

    if (!param->url || !param->file_path || !param->md5) {
        joyinside_log_err("OOM at strdup param");
        free(param->url);
        free(param->file_path);
        free(param->md5);
        free(param);
        return -1;
    }

    TaskHandle_t download_handle = NULL;
    BaseType_t xret = xTaskCreatePinnedToCoreWithCaps(file_download_task, "file_dl", 4096, param, 1, &download_handle, tskNO_AFFINITY, MALLOC_CAP_INTERNAL);
    if (xret != pdPASS || download_handle == NULL) {
        joyinside_log_err("xTaskCreate file_download_task failed");
        free(param->url);
        free(param->file_path);
        free(param->md5);
        free(param);
        return -1;
    }

    return 0;
}
