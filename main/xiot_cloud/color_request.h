#ifndef _COLOR_REQUEST_H
#define _COLOR_REQUEST_H

#include "joyinside_err.h"

typedef int (*color_params_response_func)(unsigned char *response, int len, void *user_ptr);

joyinside_err_t color_default_request(char *url, char *body, color_params_response_func response_func, void *user_ptr);

#endif

