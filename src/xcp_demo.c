#include "xcp_client.h"
#include <stddef.h>
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>

#define SERVER_URL  "test-xiot-device.aciga.com.cn:30112/endpoint"
#define TEST_URL    "159.138.58.57:8086/endpoint"

#define DID         "2KCYGe5HY5ArjT7K4fNneFiBseXihhydGBic@14713580"
#define DEV_TYPE    "urn:lingdong-spec:device:gateway:00000003:fgr1600376303903133696:ld-gw-01:1"
#define DEVICELTPK  "BkhqQS51c2OgZxEVcxPWMZWVli8kXQsQLQM86gHmLyc="
#define DEVICELTSK  "wKyGP+agMCWWooWld7JdB2gSh2hjmQGpus8GkWmoREo="
#define SERVERLTPK  "/8meBcfecxNl7pMIO0Zxbhx70A4DSGio7C2H7VzZLB8="

static void xcp_connect_cb(void *param, int is_connect)
{
    printf("[%s:%d] xcp connect(%d)\n", __func__, __LINE__, is_connect);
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
    for (int i = 0; i < read_prop_params->prop_cnt; i++) {
        result[i].status = -404;
        result[i].description = "no prop report";
    }
    cJSON *read_result = xiot_property_read_result_iq_create(id, read_prop_params->info, result, read_prop_params->prop_cnt);
    xcp_client_send(client, read_result);

    free(result);
    cJSON_Delete(read_result);
}

static void _write_prop(void *client, const char *id, xiot_query_write_prop_params_t *write_prop_params)
{
    xiot_prop_result_t *result = calloc(write_prop_params->prop_cnt, sizeof(xiot_prop_result_t));
    for (int i = 0; i < write_prop_params->prop_cnt; i++) {
        result[i].status = 0;
        result[i].description = "OK";
    }

    cJSON *write_result = xiot_property_write_result_iq_create(id, write_prop_params->info, result, write_prop_params->prop_cnt);
    xcp_client_send(client, write_result);

    free(result);
    cJSON_Delete(write_result);
}

static void _action_out(void *client, const char *id, xiot_query_action_params_t *action_in)
{
    xiot_action_result_t *result = calloc(action_in->action_cnt, sizeof(xiot_action_result_t));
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

static void xcp_msg(void *param, xiot_cloud_msg_t *msg)
{
    printf("[%s:%d] xcp msg(%d)\n", __func__, __LINE__, msg->type);
    switch (msg->type) {
    case XIOT_MSG_TYPE_IQ_QUERY_WRITE_PROP:
        _write_prop(param, msg->id, &msg->write_prop);
        break;
    case XIOT_MSG_TYPE_IQ_QUERY_READ_PROP:
        _read_prop(param, msg->id, &msg->read_prop);
        break;
    case XIOT_MSG_TYPE_IQ_QUERY_INVOKE_ACTIONS:
        _action_out(param, msg->id, &msg->action_invoke);
        break;
    case XIOT_MSG_TYPE_IQ_QUERY_READ_CHILDS:
        _get_children(param, msg->id);
        break;
    case XIOT_MSG_TYPE_IQ_RESULT_GET_ACCESS_KEY:
        break;
    case XIOT_MSG_TYPE_IQ_RESULT_SET_ACCESS_KEY:
        break;
    case XIOT_MSG_TYPE_MESSAGE_DEV_BIND:
        break;
    case XIOT_MSG_TYPE_MESSAGE_DEV_UNBIND:
        break;
    }
}

int main(void)
{
    void *client_ctx = xcp_client_new(DID, DEV_TYPE, DEVICELTPK, DEVICELTSK, SERVERLTPK);

    xcp_client_set_url(client_ctx, SERVER_URL, 0);
    xcp_client_register_notify(client_ctx, xcp_msg, xcp_connect_cb, client_ctx);

    xcp_client_start(client_ctx);

    while (1) {
        usleep(1000 * 1000);
    }

    xcp_client_stop(client_ctx);
    xcp_client_delete(client_ctx);

    return 0;
}
