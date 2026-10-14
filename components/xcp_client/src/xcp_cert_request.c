#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include "cJSON.h"
#include "hal_log.h"
#include "mbedtls/md.h"

#include "xcp_cert_request.h"
#include "xcp_http.h"

#define JSON_KEY_CODE                   "code"
#define JSON_KEY_DATA                   "data"
#define JSON_CODE_SUCCESS               "SUCCESS"

#define HTTP_HDR_JSON                   "Content-Type: application/json\r\n"

/* Bound by xcp_cert_store_register(); NULL load disables recovery. */
static xcp_cert_load_fn_t g_cert_load = NULL;

/* JD color gateway signing, mirrors the app-side color_request flow */
#define GATEWAY_SECRET_KEY              "400bd242e7c543b2a99ef4619fa3e3c5"
#define GATEWAY_APPID                   "jdsmart-device-iot"
#define GATEWAY_PARAM_VAL_MAX           64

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
 * @brief  Device certificate response handler (xcp_http_recv_cb_t signature)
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

/**
 * @brief  Extract a query parameter value from a URL
 *
 * @return
 *       - 0   On success
 *       - -1  If the parameter is absent or the buffer is too small
 */
static int _url_param_get(const char *url, const char *param_name, char *result, size_t result_size)
{
    char search_str[32];
    snprintf(search_str, sizeof(search_str), "%s=", param_name);

    const char *start = strstr(url, search_str);
    if (start == NULL) {
        return -1;
    }
    start += strlen(search_str);
    const char *end = strchr(start, '&');
    size_t len = (end != NULL) ? (size_t)(end - start) : strlen(start);

    if (len >= result_size) {
        return -1;
    }
    memcpy(result, start, len);
    result[len] = '\0';
    return 0;
}

/**
 * @brief  Build the signed URL for the JD color gateway
 *
 *         The gateway requires "t" (wall-clock ms) and "sign"
 *         (hex HMAC-SHA256 of "appid&functionId&t" with the gateway secret).
 *         A URL without a functionId parameter is returned as-is; only
 *         gateway URLs carry one.
 *
 *         The timestamp comes from gettimeofday(): the caller must have the
 *         system clock set (BLE provisioning sets it before this runs).
 *
 * @return
 *       - Non-NULL  Signed URL, heap allocated, caller frees
 *       - NULL      On allocation failure
 */
static char *_signed_url_build(const char *url)
{
    char functionid[GATEWAY_PARAM_VAL_MAX] = {0};
    if (_url_param_get(url, "functionId", functionid, sizeof(functionid)) != 0) {
        return strdup(url);
    }

    struct timeval tv = {0};
    gettimeofday(&tv, NULL);
    char timestamp_str[32] = {0};
    snprintf(timestamp_str, sizeof(timestamp_str), "%llu",
             (unsigned long long)((uint64_t)tv.tv_sec * 1000 + (uint64_t)tv.tv_usec / 1000));

    char sign_data[GATEWAY_PARAM_VAL_MAX * 2 + 32] = {0};
    snprintf(sign_data, sizeof(sign_data), "%s&%s&%s", GATEWAY_APPID, functionid, timestamp_str);

    uint8_t mac[32] = {0};
    if (mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256),
                        (const unsigned char *)GATEWAY_SECRET_KEY, strlen(GATEWAY_SECRET_KEY),
                        (const unsigned char *)sign_data, strlen(sign_data), mac) != 0) {
        hal_log_err("Request dev cert failed: hmac sign error");
        return NULL;
    }

    char sign_hex[65] = {0};
    for (int i = 0; i < 32; i++) {
        snprintf(&sign_hex[i * 2], 3, "%02x", mac[i]);
    }

    size_t signed_url_len = strlen(url) + strlen(timestamp_str) + strlen(sign_hex)
                             + strlen("&t=&sign=") + 1;
    char *signed_url = (char *)malloc(signed_url_len);
    if (signed_url == NULL) {
        hal_log_err("Request dev cert failed: no memory for signed url");
        return NULL;
    }
    int written = snprintf(signed_url, signed_url_len, "%s&t=%s&sign=%s",
                           url, timestamp_str, sign_hex);
    if (written < 0 || (size_t)written >= signed_url_len) {
        hal_log_err("Request dev cert failed: signed url truncated");
        free(signed_url);
        return NULL;
    }
    return signed_url;
}

static char *_cert_post_body_build(const char *cert_token)
{
    char *body = NULL;

    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        hal_log_err("Request dev cert failed: json create failed");
        return NULL;
    }

    if (cJSON_AddStringToObject(root, "certToken", cert_token) == NULL) {
        hal_log_err("Request dev cert failed: json add certToken failed");
        cJSON_Delete(root);
        return NULL;
    }

    body = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (body == NULL) {
        hal_log_err("Request dev cert failed: json print failed");
    }
    return body;
}

int xcp_cert_store_register(xcp_cert_load_fn_t load_fn)
{
    if (load_fn == NULL) {
        hal_log_err("Register cert store failed: load function is NULL");
        return -1;
    }

    g_cert_load = load_fn;
    return 0;
}

int xcp_cert_load(xcp_cert_info_t *info)
{
    if (g_cert_load == NULL || info == NULL) {
        return -1;
    }
    return g_cert_load(info);
}

int xcp_cert_request_dev_cert(const char *cert_token, const char *url,
                              xcp_cert_save_fn_t save_fn, xcp_cert_info_t *info)
{
    if (!cert_token || !url || !info) {
        hal_log_err("Request dev cert failed: invalid arguments");
        return XCP_CERT_ERR;
    }

    char *body = _cert_post_body_build(cert_token);
    if (body == NULL) {
        return XCP_CERT_ERR;
    }

    memset(info, 0x00, sizeof(xcp_cert_info_t));

    hal_log_info("Request dev cert from: %s", url);

    char *signed_url = _signed_url_build(url);
    if (signed_url == NULL) {
        cJSON_free(body);
        return XCP_CERT_ERR;
    }

    int ret = xcp_http_post(signed_url, 0, HTTP_HDR_JSON, body, strlen(body),
                            _cert_response_process, info);
    free(signed_url);
    cJSON_free(body);
    if (ret != 0) {
        hal_log_err("Request dev cert failed: http post error");
        return XCP_CERT_ERR;
    }

    if (info->did[0] == '\0' || info->cert[0] == '\0' || info->private_key[0] == '\0') {
        hal_log_err("Request dev cert failed: no cert info in response");
        return XCP_CERT_ERR;
    }

    if (save_fn != NULL && save_fn(info) != 0) {
        hal_log_warn("Request dev cert: persist certificate failed, "
                     "save it from info before the next reboot");
    }

    return XCP_CERT_OK;
}

void xcp_cert_request_info_dump(const xcp_cert_info_t *info)
{
    if (!info) {
        return;
    }

    hal_log_debug("cert did: %s", info->did);
    // hal_log_debug("device cert: %s", info->cert);
    // hal_log_debug("private key: %s", info->private_key);
    hal_log_debug("device certificate and private key are provisioned");
}