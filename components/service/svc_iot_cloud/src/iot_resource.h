/* 外部主机固件资源下载接口。 */

#ifndef __IOT_RESOURCE_H__
#define __IOT_RESOURCE_H__

#ifdef __cplusplus
extern "C"
{
#endif

#define DOWNLOAD_FILE_PATH   "/mcu"

/**
 * @brief 删除指定文件（若存在）。
 * @param[in] file_path 待删除文件的绝对路径。
 * @return 已删除返回 1，不存在返回 0，失败返回 -1。
 */
int spiffs_delete_if_exist(const char *file_path);

/**
 * @brief 下载固件镜像到文件并按需校验 MD5。
 * @param[in] url 固件源 URL。
 * @param[in] file_path 目标文件路径。
 * @param[in] file_size 预期文件字节数。
 * @param[in] md5 预期 MD5 字符串，长度为 32 时执行校验。
 * @return 成功返回 0，参数、打开、下载、大小或校验失败返回 -1。
 */
int file_download(const char *url, const char *file_path, int file_size, const char *md5);

#ifdef __cplusplus
}
#endif

#endif /* __IOT_RESOURCE_H__ */
