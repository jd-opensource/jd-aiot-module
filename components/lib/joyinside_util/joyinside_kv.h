#ifndef _JOYINSIDE_KV_H
#define _JOYINSIDE_KV_H

#include "esp_err.h"

void joyinside_kv_init(void);

esp_err_t joyinside_kv_set(const char *key, const void *val, int len);
esp_err_t joyinside_kv_get(const char *key, void *buf, int *len);
esp_err_t joyinside_kv_del(const char *key);

esp_err_t joyinside_kv_custom_set(const char *namespace_name, const char *key, const void *val, int len);
esp_err_t joyinside_kv_custom_get(const char *namespace_name, const char *key, void *buf, int *len);
esp_err_t joyinside_kv_custom_del(const char *namespace_name, const char *key);

esp_err_t joyinside_kv_erase(void);
#endif