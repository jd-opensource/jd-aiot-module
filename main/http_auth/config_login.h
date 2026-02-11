#ifndef __CONFIG_LOGIN_H__
#define __CONFIG_LOGIN_H__


void config_login_prepare_evloop(void *p);

int request_botid_login(char *url, const char *device_token);

#endif