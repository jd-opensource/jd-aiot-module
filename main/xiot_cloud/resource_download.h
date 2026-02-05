#ifndef __RESOURCE_DOWNLOAD_H__
#define __RESOURCE_DOWNLOAD_H__

#define DOWNLOAD_FILE_PATH      "/littlefs"

typedef void (*download_progress_cb_t)(char *file_name, size_t file_size);

int file_delete_if_exist(const char *file_name);

int file_download(char *url, char *file_name, int file_size, char *md5, download_progress_cb_t progress_cb);


#endif