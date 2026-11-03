/* 外部主机固件资源下载接口。 */

#ifndef __IOT_RESOURCE_H__
#define __IOT_RESOURCE_H__

#ifdef __cplusplus
extern "C"
{
#endif

#define DOWNLOAD_FILE_PATH "/mcu"

int spiffs_delete_if_exist(const char *file_path);

int file_download(const char *url, const char *file_path, int file_size, const char *md5);

#ifdef __cplusplus
}
#endif

#endif /* __IOT_RESOURCE_H__ */
