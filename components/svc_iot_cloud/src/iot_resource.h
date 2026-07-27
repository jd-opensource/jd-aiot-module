/*
 * iot_resource.h — download an external-host firmware image to the /mcu SPIFFS.
 *
 * Clean-room port of the reference resource_download.c. Used by the OTA action's
 * MCU (XMODEM-bridge) path: fetch the firmware over HTTPS into /mcu, verifying
 * MD5, so the XMODEM transmitter can later stream it to the external host.
 */

#ifndef __IOT_RESOURCE_H__
#define __IOT_RESOURCE_H__

#ifdef __cplusplus
extern "C" {
#endif

#define DOWNLOAD_FILE_PATH   "/mcu"

/**
 * @brief  Delete a file if it exists
 *
 * @param[in]  file_path  Absolute path
 *
 * @return 1 deleted, 0 not present, -1 on error
 */
int spiffs_delete_if_exist(const char *file_path);

/**
 * @brief  Download a firmware image to a file, verifying its MD5
 *
 * @note   Synchronous (blocks until the whole file is fetched). Runs on the
 *         caller's thread. The file is created/truncated at file_path.
 *
 * @param[in]  url        Source URL (https via cert bundle)
 * @param[in]  file_path  Destination path (under /mcu)
 * @param[in]  file_size  Expected size in bytes (must match Content-Length)
 * @param[in]  md5        Expected 32-char lowercase MD5 (verified when 32 chars)
 *
 * @return 0 on success, -1 on any failure (open/download/size/MD5 mismatch)
 */
int file_download(const char *url, const char *file_path, int file_size, const char *md5);

#ifdef __cplusplus
}
#endif

#endif /* __IOT_RESOURCE_H__ */
