#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "hal_log.h"
#include "hal_http.h"

#include "xcp_cert_request.h"

#define CERT_POST_BODY_BUF_LEN          128

#define JSON_KEY_CODE                   "code"
#define JSON_KEY_DATA                   "data"
#define JSON_CODE_SUCCESS               "SUCCESS"

#define HTTP_HDR_JSON           "Content-Type: application/json\r\n"

#define CERT_POST_BODY(buf, len, cert_token) \
    do { \
        snprintf((buf), (len), "{\"certToken\":\"%s\"}", cert_token); \
    } while(0)

/**
 * @brief  Parse the response, check that the code field is SUCCESS, and return the data object
 */
static cJSON *_parse_response_head(unsigned char *response, int len)
{
    cJSON *data = NULL;

    cJSON *root = cJSON_ParseWithLengthOpts((const char *)response, len, NULL, 0);
    if (root == NULL || !cJSON_IsObject(root)) {
        hal_log_err("Failed to parse JSON");
        goto parse_response_head_end;
    }

    cJSON *code = cJSON_GetObjectItem(root, JSON_KEY_CODE);
    if (code == NULL || !cJSON_IsString(code) || !code->valuestring) {
        hal_log_err("Failed to get code field");
        goto parse_response_head_end;
    }

    if (strncmp(code->valuestring, JSON_CODE_SUCCESS, strlen(JSON_CODE_SUCCESS)) != 0) {
        hal_log_err("Response code is not SUCCESS: %s", code->valuestring);
        goto parse_response_head_end;
    }

    data = cJSON_GetObjectItem(root, JSON_KEY_DATA);
    if (data == NULL || !cJSON_IsObject(data)) {
        hal_log_err("Failed to get data field");
        data = NULL;
        goto parse_response_head_end;
    }

parse_response_head_end:
    if (root) {
        if (data) {
            /* Detach data from root so it is not freed together with root */
            cJSON_DetachItemViaPointer(root, data);
        }
        cJSON_Delete(root);
    }

    return data;
}

/**
 * @brief  Device certificate response handler (hal_http_recv_cb_t signature)
 */
static int _cert_response_process(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    (void)offset;
    (void)content_length;

    int ret = XCP_CERT_ERR;
    xcp_cert_info_t *info = (xcp_cert_info_t *)param;

    cJSON *data = _parse_response_head(buf, len);
    if (data == NULL) {
        goto cert_response_process_end;
    }

    cJSON *did = cJSON_GetObjectItem(data, "did");
    if (!did || !cJSON_IsString(did) || !did->valuestring) {
        hal_log_err("Failed to get did field");
        goto cert_response_process_end;
    }

    cJSON *device_cert = cJSON_GetObjectItem(data, "deviceCertificate");
    if (!device_cert || !cJSON_IsString(device_cert) || !device_cert->valuestring) {
        hal_log_err("Failed to get deviceCertificate field");
        goto cert_response_process_end;
    }

    cJSON *private_key = cJSON_GetObjectItem(data, "privateKey");
    if (!private_key || !cJSON_IsString(private_key) || !private_key->valuestring) {
        hal_log_err("Failed to get privateKey field");
        goto cert_response_process_end;
    }

    if (info) {
        if (strlen(did->valuestring) >= sizeof(info->did) ||
            strlen(device_cert->valuestring) >= sizeof(info->cert) ||
            strlen(private_key->valuestring) >= sizeof(info->private_key)) {
            hal_log_err("Request dev cert failed: buffer too small");
            goto cert_response_process_end;
        }

        snprintf(info->did, sizeof(info->did), "%s", did->valuestring);
        snprintf(info->cert, sizeof(info->cert), "%s", device_cert->valuestring);
        snprintf(info->private_key, sizeof(info->private_key), "%s", private_key->valuestring);
    }

    ret = XCP_CERT_OK;

cert_response_process_end:

    if (data) {
        cJSON_Delete(data);
    }

    return ret;
}

int xcp_cert_request_dev_cert(const char *cert_token, const char *url, xcp_cert_info_t *info)
{
    if (!cert_token || !url || !info) {
        hal_log_err("Request dev cert failed: invalid arguments");
        return XCP_CERT_ERR;
    }

    char body[CERT_POST_BODY_BUF_LEN] = {0};
    CERT_POST_BODY(body, sizeof(body), cert_token);

    memset(info, 0x00, sizeof(xcp_cert_info_t));

    hal_log_info("Request dev cert from: %s", url);

    if (hal_http_post(url, 0, HTTP_HDR_JSON, body, strlen(body),
                _cert_response_process, info) != 0) {
        hal_log_err("Request dev cert failed: http post error");
        return XCP_CERT_ERR;
    }

    if (info->did[0] == '\0' || info->cert[0] == '\0' || info->private_key[0] == '\0') {
        hal_log_err("Request dev cert failed: no cert info in response");
        return XCP_CERT_ERR;
    }

    return XCP_CERT_OK;
}

void xcp_cert_request_info_dump(const xcp_cert_info_t *info)
{
    if (!info) {
        return;
    }

    hal_log_debug("cert did: %s", info->did);
    hal_log_debug("device cert: %s", info->cert);
    hal_log_debug("private key: %s", info->private_key);
}