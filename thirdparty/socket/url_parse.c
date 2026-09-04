#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <errno.h>
#include "hal_log.h"

int url_parse(const char *url, char *scheme, int max_scheme_len, char *host, int max_host_len, int *port, char *path, int max_path_len)
{
    if (url == NULL || scheme == NULL || max_scheme_len <= 0 ||
        host == NULL || max_host_len <= 0 || port == NULL ||
        path == NULL || max_path_len < 2) {
        hal_log_err("invalid url_parse arguments");
        return -1;
    }

    const char *scheme_end_ptr = strstr(url, "://");
    const char *host_ptr;
    if (scheme_end_ptr == NULL) {
        scheme[0] = 0;
        host_ptr = url;
    } else {
        int scheme_len = scheme_end_ptr - url;
        if (scheme_len >= max_scheme_len) {
            hal_log_err("scheme_len is too small, need(%d), real(%d)", scheme_len + 1, max_scheme_len);
            return -1;
        }
        memcpy(scheme, url, scheme_len);
        scheme[scheme_len] = 0;
        host_ptr = scheme_end_ptr + 3;
    }

    const char *authority_end_ptr = strpbrk(host_ptr, "/?#");
    int host_len;
    if (authority_end_ptr == NULL) {
        host_len = strlen(host_ptr);
        path[0] = '/';
        path[1] = 0;
    } else {
        host_len = authority_end_ptr - host_ptr;
        const char *fragment_ptr = strchr(authority_end_ptr, '#');
        int path_len;
        if (fragment_ptr == NULL) {
            path_len = strlen(authority_end_ptr);
        } else {
            path_len = fragment_ptr - authority_end_ptr;
        }
        int offset = (authority_end_ptr[0] == '/') ? 0 : 1;
        if (path_len + offset >= max_path_len) {
            hal_log_err("path_len is too small, need(%d), real(%d)", path_len + offset + 1, max_path_len);
            return -1;
        }
        if (offset == 1) {
            path[0] = '/';
        }
        memcpy(path + offset, authority_end_ptr, path_len);
        path[offset + path_len] = 0;
    }

    const char *authority_end = host_ptr + host_len;
    const char *host_start = host_ptr;

    for (const char *p = host_ptr; p < authority_end; p++) {
        if (*p == '@') {
            host_start = p + 1;
        }
    }

    const char *port_ptr = NULL;
    const char *host_end;
    if (host_start < authority_end && *host_start == '[') {
        const char *bracket_end = memchr(host_start, ']', authority_end - host_start);
        if (bracket_end == NULL) {
            hal_log_err("unterminated IPv6 literal in url(%s)", url);
            return -1;
        }
        host_end = bracket_end;
        host_start++;
        if (bracket_end[1] == ':') {
            port_ptr = bracket_end + 1;
        }
    } else {
        port_ptr = memchr(host_start, ':', authority_end - host_start);
        host_end = (port_ptr != NULL) ? port_ptr : authority_end;
    }

    if (port_ptr != NULL) {
        const char *port_str = port_ptr + 1;
        char *end_ptr;
        errno = 0;
        long port_val = strtol(port_str, &end_ptr, 10);
        if (port_str[0] == '\0' || !isdigit((unsigned char)port_str[0]) ||
            end_ptr != authority_end || errno == ERANGE ||
            port_val < 1 || port_val > 65535) {
            hal_log_err("invalid port in url(%s)", url);
            return -1;
        }
        *port = (int)port_val;
    } else {
        *port = 0;
    }

    if (host_end - host_start >= max_host_len) {
        hal_log_err("host_len is too small, need(%d), real(%d)", (int)(host_end - host_start) + 1, max_host_len);
        return -1;
    }
    memcpy(host, host_start, host_end - host_start);
    host[host_end - host_start] = 0;

    return 0;
}
