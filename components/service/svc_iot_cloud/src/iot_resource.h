/*
 * iot_resource.h — 将外部主机固件镜像下载到 /mcu SPIFFS。
 * 用于 OTA 动作的 MCU（XMODEM 桥接）路径：通过 HTTPS 获取固件，
 * 经 MD5 校验后保存到 /mcu，供 XMODEM 发送端使用。
 */

#ifndef __IOT_RESOURCE_H__
#define __IOT_RESOURCE_H__

#ifdef __cplusplus
extern "C" {
#endif

#define DOWNLOAD_FILE_PATH   "/mcu"

/**
 * @brief 删除指定文件（若存在）。
 * @param[in] file_path 绝对路径
 * @return 1 表示已删除，0 表示不存在，-1 表示失败
 */
int spiffs_delete_if_exist(const char *file_path);

/**
 * @brief 下载固件镜像到文件并校验 MD5。
 * @note 同步执行，占用调用方线程。
 * @param[in] url 源 URL（HTTPS 使用证书包）
 * @param[in] file_path 目标路径（位于 /mcu 下）
 * @param[in] file_size 预期字节数，必须与 Content-Length 一致
 * @param[in] md5 预期的 32 字符小写 MD5；长度为 32 时执行校验
 * @return 成功返回 0；打开、下载、大小或 MD5 校验失败返回 -1
 */
int file_download(const char *url, const char *file_path, int file_size, const char *md5);

#ifdef __cplusplus
}
#endif

#endif /* __IOT_RESOURCE_H__ */
