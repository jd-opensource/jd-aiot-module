#ifndef __GLOBAL_H__
#define __GLOBAL_H__

#ifdef __cplusplus
extern "C" {
#endif

void global_init(void);

void *get_quick_evloop(void);
void *get_global_evloop(void);

char *global_did_get(void);
int global_did_set(char *did);

char *global_cert_token_get(void);
int global_cert_token_set(char *token);
void global_free_token(void);

char *global_botid_get(void);
int global_botid_set(char *botid);

char *global_audio_config_str_get(void);
int global_audio_config_str_set(char *config);

char *global_device_token_get(void);
int global_device_token_set(char *device_token);
#ifdef __cplusplus
}
#endif




#endif