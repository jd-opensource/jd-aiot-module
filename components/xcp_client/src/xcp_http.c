#include <stddef.h>

#include "hal_http.h"
#include "xcp_http.h"

static xcp_http_hooks_t s_hooks = {0};

int xcp_http_hooks_register(const xcp_http_hooks_t *hooks)
{
    if (hooks == NULL) {
        s_hooks = (xcp_http_hooks_t){0};
        return 0;
    }

    if (hooks->post == NULL || s_hooks.post != NULL) {
        return -1;
    }

    s_hooks = *hooks;
    return 0;
}

void xcp_http_hooks_unregister(void)
{
    s_hooks = (xcp_http_hooks_t){0};
}

int xcp_http_hooks_is_registered(void)
{
    return s_hooks.post != NULL;
}

int xcp_http_post(const char *url, int opt_port, const char *headers, const char *body,
                  int body_len, xcp_http_recv_cb_t recv_cb, void *param)
{
    if (s_hooks.post != NULL) {
        return s_hooks.post(url, opt_port, headers, body, body_len, recv_cb, param);
    }
    return hal_http_post(url, opt_port, headers, body, body_len, recv_cb, param);
}
