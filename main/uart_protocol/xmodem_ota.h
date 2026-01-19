#ifndef __XMODEM_OTA_H__
#define __XMODEM_OTA_H__

#include <stdint.h>
#include <string.h>

void *xmodem_get_handle_ctx(void);

void *xmodem_start(char *fireware_name, size_t fireware_size);

int xmodem_stop(void);


#endif