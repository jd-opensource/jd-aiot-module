#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "joyinside_http.h"
#include "hmac_signature.h"
#include "joyinside_time.h"
#include "params.h"
#include "joyinside_log.h"
#include "joyinside_kv.h"

#include "cJSON.h"

static int get_botid_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    printf("get botid recv: %s\n", buf);
    //{"state":"SUCCESS","code":"0000","data":"b44feb8d4a0445daa08635b6cc06d55f"}
    cJSON *root_obj = cJSON_Parse((char *)buf);
    if (!root_obj) {
        goto get_botid_cb_end;
    }
    cJSON *state_obj = cJSON_GetObjectItem(root_obj, "state");
    if (!state_obj || !cJSON_IsString(state_obj) || state_obj->valuestring == NULL || 
        (strncmp(state_obj->valuestring, "SUCCESS", strlen(state_obj->valuestring)) != 0)) {
        goto get_botid_cb_end;
    }

get_botid_cb_end:
    if (root_obj) {
        cJSON_Delete(root_obj);
    }
    return 0;
}

static int get_token_cb(void *param, unsigned char *buf, int len, int offset, int content_length)
{
    printf("get token recv: %s\n", buf);
    int ret = 0;
    char *header = NULL,  *request_json = NULL;
    cJSON *root_obj = cJSON_Parse((char *)buf);
    if (!root_obj) {
        joyinside_log_err("Response joyinside cloud token ins't Json.");
        goto get_token_cb_end;
    }
    cJSON *token_obj = cJSON_GetObjectItem(root_obj, "accessToken");
    if (!token_obj || !cJSON_IsString(token_obj) || !token_obj->valuestring) {
        joyinside_log_err("Response joyinside cloud token not find the accessToken.");
        goto get_token_cb_end;
    }
    
    header = malloc(1024);
    if (!header) {
        joyinside_log_err("OOM at alloc request botid header.");
        goto get_token_cb_end;
    }
    memset(header, 0x00, 1024);

    request_json = malloc(1024);
    if (!request_json) {
        joyinside_log_err("OOM at alloc request botid header.");
        goto get_token_cb_end;
    }
    memset(request_json, 0x00, 1024);

    snprintf(header, 1024, 
            "Authorization: Bearer %s\r\n"
            "Content-Type: application/json; charset=utf-8", token_obj->valuestring);

    snprintf(request_json, 1024,
            "{\"appId\": \"%s\",\"deviceId\":\"%s\","
             "\"type\":\"APP_ROBOT\",\"vendorId\":\"%s\","
             "\"name\":\"jd_test\"}", APPID, (char *)param, VENDID);

    printf("reqeuest json: %s\n", request_json);

#define DEVICE_REGISTER "https://joyinside.jd.com/device/register"
    
    ret = joyinside_http_post(DEVICE_REGISTER, 0, header, request_json, strlen(request_json), get_botid_cb, NULL);

get_token_cb_end:
    if (header) {
        free(header);
    }
    if (request_json) {
        free(request_json);
    }
    cJSON_Delete(root_obj);  
    return ret;
}

int get_token(char *did)
{
    joyinside_log_debug(">>>get token did: %s", did);

    char *buf = malloc(1024);
    char timestamp_str[32] = {0x00};
    char nonce[33] = {0x00};
    char sign[33] = {0x00};

    joyinside_timestamp_ms_str(timestamp_str);
    joyinside_random_string(nonce, sizeof(nonce)-1);

    int ret = joyinside_cloud_signature(ACCESSKEY_ID, ACCESSKEY_SECRET, nonce, timestamp_str, NULL, sign);
    if ( ret != 0) {
        joyinside_log_debug("joyinside_cloud_signature error %d.", ret);
    }

    snprintf(buf, 1024,
        "{\"accessVersion\":\"V2\",\"accessTimestamp\":\"%s\","
        "\"accessNonce\":\"%s\",\"accessKeyId\":\"%s\",\"accessSign\":\"%s\","
        "\"vendorId\":\"%s\"}",
        timestamp_str, nonce, ACCESSKEY_ID, sign, VENDID);

#define GET_TOKEN_URL "https://joyinside.jd.com/auth/getToken"
#define GET_TOKEN_HEADER "Content-Type: application/json"

    ret = joyinside_http_post(GET_TOKEN_URL, 0, GET_TOKEN_HEADER, buf, strlen(buf), get_token_cb, (void *)did);
    free(buf);
    return ret;
}