#ifndef __RESOURCE_DOWNLOAD_H__
#define __RESOURCE_DOWNLOAD_H__

#define DOWNLOAD_FILE_PATH      "/mcu"

typedef void (*download_progress_cb_t)(int result, void *user_data);

int spiffs_delete_if_exist(const char *file_name);

int file_download(char *url, char *file_name, int file_size, char *md5, download_progress_cb_t cb, void *user_data);

int simple_file_download(char *url, char *file_path);

int file_download_thread(char *url, char *file_path, int file_size, char *md5,
                         download_progress_cb_t cb, void *user_data);

#endif