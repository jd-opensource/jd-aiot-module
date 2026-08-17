#ifndef __URL_PARSE_H__
#define __URL_PARSE_H__

#include <stddef.h>

int url_parse(const char *url, char *scheme, size_t max_scheme_len, char *host, size_t max_host_len, int *port, char *path, size_t max_path_len);

#endif
