#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>

#include "hal_log.h"
#include "mbedtls/md5.h"

#include "xcp_client.h"
#include "xcp_demo.h"
#include "xcp_cert_request.h"

static int g_running = 1;
static const char *g_demo_did = DEV_DID;

static void _demo_sig_handler(int sig)
{
    hal_log_info("Catch signal(%d), exit", sig);
    g_running = 0;
}

static void xcp_connect_cb(void *param, int is_connect)
{
    hal_log_info("[%s:%d] xcp connect(%d)", __func__, __LINE__, is_connect);
}

static void _get_children(void *client, const char *id)
{
    cJSON *get_child = xiot_get_children_result_iq_create(id, NULL, 0);
    xcp_client_send(client, get_child);
    cJSON_Delete(get_child);
}

static void _read_prop(void *client, const char *id, xiot_query_read_prop_params_t *read_prop_params)
{
    xiot_prop_result_t *result = calloc(read_prop_params->prop_cnt, sizeof(xiot_prop_result_t));
    if (!result) {
        hal_log_err("Allocate read prop result failed");
        return;
    }
    for (int i = 0; i < read_prop_params->prop_cnt; i++) {
        result[i].status = -404;
        result[i].description = "no prop report";
    }
    cJSON *read_result = xiot_property_read_result_iq_create(id, read_prop_params->info, result,
                                                            read_prop_params->prop_cnt);
    xcp_client_send(client, read_result);

    free(result);
    cJSON_Delete(read_result);
}

static void _write_prop(void *client, const char *id, xiot_query_write_prop_params_t *write_prop_params)
{
    xiot_prop_result_t *result = calloc(write_prop_params->prop_cnt, sizeof(xiot_prop_result_t));
    if (!result) {
        hal_log_err("Allocate write prop result failed");
        return;
    }
    for (int i = 0; i < write_prop_params->prop_cnt; i++) {
        result[i].status = 0;
        result[i].description = "OK";
    }

    cJSON *write_result = xiot_property_write_result_iq_create(id, write_prop_params->info, result,
                                                              write_prop_params->prop_cnt);
    xcp_client_send(client, write_result);

    free(result);
    cJSON_Delete(write_result);
}

static void _action_out(void *client, const char *id, xiot_query_action_params_t *action_in)
{
    xiot_action_result_t *result = calloc(action_in->action_cnt, sizeof(xiot_action_result_t));
    if (!result) {
        hal_log_err("Allocate action result failed");
        return;
    }
    for (int i = 0; i < action_in->action_cnt; i++) {
        result[i].status = 0;
        result[i].description = NULL;
        result[i].action.arg_cnt = 0;
        result[i].action.args = NULL;
        result[i].action.info = action_in->actions[i].info;
    }
    cJSON *action_out = xiot_action_result_iq_create(id, result, action_in->action_cnt);
    xcp_client_send(client, action_out);

    free(result);
    cJSON_Delete(action_out);
}

static void _access_key_process(const char *access_key)
{
    uint8_t output[16];
    char device_token[33];

    if (mbedtls_md5((const unsigned char *)access_key, strlen(access_key), output) != 0) {
        hal_log_err("MD5 compute failed");
        return;
    }
    for (int i = 0; i < 16; i++) {
        sprintf(&device_token[i * 2], "%02x", output[i]);
    }
    device_token[32] = '\0';
    hal_log_info("device Token: %s", device_token);
}

static void xcp_msg(void *ctx, xiot_cloud_msg_t *msg, void *param)
{
    (void)param;

    hal_log_info("[%s:%d] xcp msg(%d)", __func__, __LINE__, msg->type);
    switch (msg->type) {
        case XIOT_MSG_TYPE_IQ_QUERY_WRITE_PROP:
            _write_prop(ctx, msg->id, &msg->write_prop);
            break;
        case XIOT_MSG_TYPE_IQ_QUERY_READ_PROP:
            _read_prop(ctx, msg->id, &msg->read_prop);
            break;
        case XIOT_MSG_TYPE_IQ_QUERY_INVOKE_ACTIONS:
            _action_out(ctx, msg->id, &msg->action_invoke);
            break;
        case XIOT_MSG_TYPE_IQ_QUERY_READ_CHILDS:
            _get_children(ctx, msg->id);
            break;
        case XIOT_MSG_TYPE_IQ_RESULT_GET_ACCESS_KEY:
            if (msg->get_key.access_key != NULL) {
                hal_log_info("accessKey: %s", msg->get_key.access_key);
                _access_key_process(msg->get_key.access_key);
            }
            break;
        case XIOT_MSG_TYPE_IQ_RESULT_SET_ACCESS_KEY:
            break;
        case XIOT_MSG_TYPE_MESSAGE_DEV_BIND:
            if (!strcmp(msg->dev_bind_unbind.did, g_demo_did)) {
                hal_log_info("dev bind: user_id(%s)", msg->dev_bind_unbind.ownerId);
            }
            break;
        case XIOT_MSG_TYPE_MESSAGE_DEV_UNBIND:
            if (!strcmp(msg->dev_bind_unbind.did, g_demo_did)) {
                hal_log_info("device unbind by user(%s)!", msg->dev_bind_unbind.ownerId);
            }
            break;
        case XIOT_MSG_TYPE_IQ_RESULT_START_TRANSMISSION:
            break;
        case XIOT_MSG_TYPE_IQ_RESULT_STOP_TRANSMISSION:
            hal_log_info("Received stop-transmission result");
            break;
        case XIOT_MSG_TYPE_IQ_RESULT_GET_TIMESTAMP:
            if (msg->get_timestamp.receive != NULL && msg->get_timestamp.transmit != NULL) {
                uint64_t receive_time = strtoull(msg->get_timestamp.receive, NULL, 16);
                uint64_t transmit_time = strtoull(msg->get_timestamp.transmit, NULL, 16);
                hal_log_info("cloud timestamp, receive(%llu) transmit(%llu), offset(%llu)",
                             (unsigned long long)receive_time, (unsigned long long)transmit_time,
                             (unsigned long long)(transmit_time - receive_time / 2));
            }
            break;
        case XIOT_MSG_TYPE_IQ_ERROR:
            break;
        default:
            break;
    }
}

#if (XCP_CONNECT_MODE == XCP_TLS_CRT_MODE)

static xcp_cert_info_t g_demo_cert;

/**
 * @brief  Certificate-mode login flow: request the device certificate from the
 *         default certificate URL, then build the default access point URL
 *
 * @return
 *       - 0  On success
 *       - -1 On failure
 */
static int _demo_cert_login(char *url_buf, int url_len)
{
    if (xcp_cert_request_dev_cert(DEV_CERT_TOKEN, TEST_CERT_REQUEST_URL, &g_demo_cert) != XCP_CERT_OK) {
        hal_log_err("Request dev cert error.");
        return -1;
    }

    xcp_cert_request_info_dump(&g_demo_cert);

    g_demo_did = g_demo_cert.did;

    snprintf(url_buf, url_len, TEST_CERT_SERVER_URL_FMT, g_demo_cert.did,
            DEV_PRODUCT_ID, DEV_FEATURE_VERSION);

    return 0;
}

#endif

int main(void)
{
    char url_buf[DEMO_URL_MAX_LEN] = {0};
    const char *crt = NULL;
    const char *key = NULL;

    signal(SIGINT, _demo_sig_handler);

#if (XCP_CONNECT_MODE == XCP_TLS_CRT_MODE)
    /* Certificate mode: request the device certificate via HTTP first, then establish the XCP connection */
    if (_demo_cert_login(url_buf, sizeof(url_buf)) != 0) {
        hal_log_err("Cert login prepare error.");
        return -1;
    }
    crt = g_demo_cert.cert;
    key = g_demo_cert.private_key;
#else
    snprintf(url_buf, sizeof(url_buf), "%s", TEST_SERVER_URL);
#endif

    hal_log_info("Connect iot cloud url: %s", url_buf);

    void *client_ctx = xcp_client_new(g_demo_did, DEV_TYPE, crt, key);
    if (!client_ctx) {
        return -1;
    }

    if (xcp_client_set_url(client_ctx, url_buf, 0) != 0) {
        xcp_client_delete(client_ctx);
        return -1;
    }
    xcp_client_register_notify(client_ctx, xcp_msg, xcp_connect_cb, client_ctx);

    xcp_client_start(client_ctx);

    while (g_running) {
        sleep(1);
    }

    xcp_client_stop(client_ctx);
    xcp_client_delete(client_ctx);

    return 0;
}