#include <stddef.h>

#include "hal_websocket.h"
#include "xcp_ws.h"

static xcp_ws_hooks_t s_hooks = {0};

static tls_param_t _tls_param_convert(const xcp_ws_tls_param_t *source)
{
    tls_param_t target = {0};

    target.ca_crt = source->ca_crt;
    target.ca_crt_len = source->ca_crt_len;
    target.dev_crt = source->dev_crt;
    target.dev_crt_len = source->dev_crt_len;
    target.private_key = source->private_key;
    target.private_key_len = source->private_key_len;
    target.psk = source->psk;
    target.psk_len = source->psk_len;
    target.psk_id = source->psk_id;
    target.psk_id_len = source->psk_id_len;
    return target;
}

int xcp_ws_hooks_register(const xcp_ws_hooks_t *hooks)
{
    if (hooks == NULL) {
        s_hooks = (xcp_ws_hooks_t){0};
        return 0;
    }

    if (hooks->connect == NULL || hooks->disconnect == NULL || hooks->write == NULL ||
        hooks->write_text == NULL || hooks->read == NULL) {
        return -1;
    }

    s_hooks = *hooks;
    return 0;
}

void xcp_ws_hooks_unregister(void)
{
    s_hooks = (xcp_ws_hooks_t){0};
}

int xcp_ws_hooks_is_registered(void)
{
    return s_hooks.connect != NULL || s_hooks.disconnect != NULL || s_hooks.write != NULL ||
           s_hooks.write_text != NULL || s_hooks.read != NULL;
}

void *xcp_ws_connect(const char *url, int opt_port, const xcp_ws_tls_param_t *tls_param,
                     uint32_t timeout_ms)
{
    if (url == NULL || url[0] == '\0' || opt_port < 0 || opt_port > 65535) {
        return NULL;
    }
    if (s_hooks.connect != NULL) {
        return s_hooks.connect(url, opt_port, tls_param, timeout_ms);
    }

    if (tls_param != NULL) {
        tls_param_t hal_tls_param = _tls_param_convert(tls_param);
        return hal_ws_connect(url, opt_port, &hal_tls_param, timeout_ms);
    }
    return hal_ws_connect(url, opt_port, NULL, timeout_ms);
}

void xcp_ws_disconnect(void *ctx)
{
    if (!ctx) {
        return;
    }
    if (s_hooks.disconnect != NULL) {
        s_hooks.disconnect(ctx);
        return;
    }
    hal_ws_disconnect(ctx);
}

int xcp_ws_write(void *ctx, const uint8_t *buf, int len, uint32_t timeout_ms)
{
    if (ctx == NULL || len < 0 || (len > 0 && buf == NULL)) {
        return -1;
    }
    if (s_hooks.write != NULL) {
        return s_hooks.write(ctx, buf, len, timeout_ms);
    }
    return hal_ws_write(ctx, buf, len, timeout_ms);
}

int xcp_ws_write_text(void *ctx, const uint8_t *buf, int len, uint32_t timeout_ms)
{
    if (ctx == NULL || len < 0 || (len > 0 && buf == NULL)) {
        return -1;
    }
    if (s_hooks.write_text != NULL) {
        return s_hooks.write_text(ctx, buf, len, timeout_ms);
    }
    return hal_ws_write_text(ctx, buf, len, timeout_ms);
}

int xcp_ws_read(void *ctx, uint8_t *buf, int len, uint32_t timeout_ms)
{
    if (ctx == NULL || len < 0 || (len > 0 && buf == NULL)) {
        return -1;
    }
    if (s_hooks.read != NULL) {
        return s_hooks.read(ctx, buf, len, timeout_ms);
    }
    return hal_ws_read(ctx, buf, len, timeout_ms);
}
