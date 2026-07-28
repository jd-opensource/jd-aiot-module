#include "iot_cloud.h"

#include <stdint.h>
#include <string.h>

#include "joyinside_log.h"

#include "app_mem.h"
#include "svc_dev_info.h"
#include "xcp_client.h"
#include "iot_msg.h"

/* Buffer layout mirrors the reference (cloud.c): the certificate, private key
   and access URL live in one persistent PSRAM block. The xcp_client aliases the
   cert/key pointers (xcp_new stores them, not a copy) and dereferences them on
   every (re)connect from its own thread — so this block MUST outlive the client;
   it is never freed for the life of the link. */
#define IOT_DEV_CERT_MAX   1024
#define IOT_DEV_KEY_MAX    512
#define IOT_URL_MAX        256
#define IOT_BUF_SIZE       (IOT_DEV_CERT_MAX + IOT_DEV_KEY_MAX + IOT_URL_MAX)
#define IOT_DID_MAX        64

static const char *TAG = "iot_cloud";

static void *s_ctx;      /* xcp_client handle; NULL until started */
static char *s_buf;      /* persistent cert/key/url block (aliased by the client) */
static bool s_started;
static bool s_connected; /* link up/down; set from iot_msg's connect callback */

bool iot_cloud_is_started(void)
{
    return s_started;
}

void *iot_cloud_get_client(void)
{
    return s_ctx;
}

bool iot_cloud_is_connected(void)
{
    return s_connected;
}

void iot_cloud_set_connected(bool connected)
{
    s_connected = connected;
}

esp_err_t iot_cloud_start(void)
{
    if (s_started) {
        return ESP_OK;
    }

    s_buf = (char *)app_mem_alloc_psram(IOT_BUF_SIZE);
    if (!s_buf) {
        joyinside_log_err(TAG, "OOM allocating %d-byte cert buffer", IOT_BUF_SIZE);
        return ESP_ERR_NO_MEM;
    }
    memset(s_buf, 0, IOT_BUF_SIZE);

    char *cert = s_buf;
    char *key  = s_buf + IOT_DEV_CERT_MAX;
    char *url  = s_buf + IOT_DEV_CERT_MAX + IOT_DEV_KEY_MAX;

    esp_err_t status = ESP_ERR_NOT_FOUND;

    if (dev_info_get(KV_DEV_CERT, cert, IOT_DEV_CERT_MAX) != ESP_OK ||
        dev_info_get(KV_DEV_PRIVATE_KEY, key, IOT_DEV_KEY_MAX) != ESP_OK ||
        dev_info_get(KV_ACCESS_POINT_URL, url, IOT_URL_MAX) != ESP_OK) {
        joyinside_log_warn(TAG, "xiot cert material absent; device not provisioned for control cloud");
        goto fail;
    }

    char did[IOT_DID_MAX] = {0};
    if (dev_info_get(KV_DEV_DID, did, sizeof(did)) != ESP_OK) {
        joyinside_log_warn(TAG, "No DID; cannot connect xiot cloud");
        goto fail;
    }

    uint32_t pid = 0;
    if (dev_info_get(KV_DEV_PID, (char *)&pid, sizeof(pid)) != ESP_OK) {
        joyinside_log_warn(TAG, "No PID; cannot connect xiot cloud");
        goto fail;
    }

    /* feature_version defaults to 1 when unset, 1:1 with the reference. */
    uint8_t feature_version = 1;
    if (dev_info_get(KV_DEV_FEATURE_VERSION, (char *)&feature_version, sizeof(feature_version)) != ESP_OK) {
        joyinside_log_warn(TAG, "No feature version; using default 1");
        feature_version = 1;
    }

    size_t used = strlen(url);
    snprintf(url + used, IOT_URL_MAX - used, "/%s/%u/%u", did, (unsigned)pid, (unsigned)feature_version);
    joyinside_log_info(TAG, "Connect xiot cloud url: %s", url);

    /* dev_type is passed as (char *)&feature_version, 1:1 with the reference
       (xcp_client_new strdup's it immediately, so the local's lifetime is fine).
       This is a faithful port of a behaviour that cannot be verified without the
       real JD cloud; see the S2.4 decision note in the handoff. */
    s_ctx = xcp_client_new(did, (const char *)&feature_version, cert, key);
    if (!s_ctx) {
        joyinside_log_err(TAG, "xcp_client_new failed");
        status = ESP_ERR_NO_MEM;
        goto fail;
    }

    xcp_client_set_url(s_ctx, url, 0);
    xcp_client_register_notify(s_ctx, iot_msg_dispatch, iot_connect_cb, s_ctx);
    if (xcp_client_start(s_ctx) != 0) {
        joyinside_log_err(TAG, "xcp_client_start failed");
        xcp_client_delete(s_ctx);
        s_ctx = NULL;
        status = ESP_FAIL;
        goto fail;
    }

    s_started = true;
    return ESP_OK;

fail:
    app_mem_free(s_buf);
    s_buf = NULL;
    return status;
}
