#ifndef __OTA_MESSAGE_H__
#define __OTA_MESSAGE_H__

#include "xcp_client.h"


#define OTA_MD5_STRING_LEN      32

void cloud_ota_state_report(void *usr_dat, int ota_state, int result, int percent);

const char *ac_check_ota(xiot_props_t *p, char *md5);

#endif