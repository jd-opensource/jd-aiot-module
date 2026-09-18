#include <string.h>

#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "global.h"
#include "dev_info.h"
#include "hal_log.h"
#include "hal_err.h"
#include "hal_time.h"
#include "event_definitions.h"
#include "color_request.h"

#include "config_login.h"

#define TMP_MAX_LEN 1024

#define CERT_POST_BODY(buf, len, cert_token) \
    do { \
        snprintf((buf), (len), "{\"certToken\":\"%s\"}", cert_token); \
    } while(0)

static int request_public_config(char *url, char **devcert_url);
static int request_dev_cert(const char *token, char *url);

void config_login_prepare_evloop(void *p)
{
    int n_event = -1;
    char *dev_cert_url = NULL;
    char *tmp = (char *)malloc(TMP_MAX_LEN);
    if ( !tmp ) {
        hal_log_err("OOM at alloc(%d) url buffer int propare init.", TMP_MAX_LEN);
        //usleep(10);
        vTaskDelay(50 / portTICK_PERIOD_MS);
        n_event = SYSTEM_EVENT_PREPARE_INIT;
        goto propare_init_task_end;
    }

    if (get_info_by_key(KV_ACCESS_POINT_URL, tmp, TMP_MAX_LEN) != HAL_OK) {
        memset(tmp, 0x00, TMP_MAX_LEN);
        if (get_info_by_key(KV_CONFIG_REQUEST_URL, tmp, TMP_MAX_LEN) != HAL_OK) {
            hal_log_err("Get config request url error.");
            n_event = SYSTEM_EVENT_INFO_CHECK;//not find bind info, jump the info check
            goto propare_init_task_end;
        }

        if (request_public_config(tmp, &dev_cert_url) != HAL_OK ) {
            hal_log_err("Request public config error.");
            n_event = SYSTEM_EVENT_PREPARE_INIT;
            goto propare_init_task_end;
        }
    }

    //request iot info
    if ((get_info_by_key(KV_DEV_DID, tmp, TMP_MAX_LEN) != HAL_OK) ||
        (get_info_by_key(KV_DEV_CERT, tmp, TMP_MAX_LEN) != HAL_OK) ||
        (get_info_by_key(KV_DEV_PRIVATE_KEY, tmp, TMP_MAX_LEN) != HAL_OK)) {

        memset(tmp, 0x00, TMP_MAX_LEN);
        hal_log_info("Request dev_cert_url: %s", dev_cert_url?dev_cert_url:"NULL");

        if (dev_cert_url && global_cert_token_get()) {
            hal_log_debug("Need to request dev cert.");
            if (request_dev_cert(global_cert_token_get(), dev_cert_url) != HAL_OK) {
                hal_log_err("Failed to request the dev cert");
                n_event = SYSTEM_EVENT_PREPARE_INIT;
                goto propare_init_task_end;
            }
        } else {
            hal_log_err("not the dev_cert_url or token.");
            n_event = SYSTEM_EVENT_INFO_CHECK;//not find bind info, jump the info check
            goto propare_init_task_end;
        }
    }

    n_event = SYSTEM_EVENT_CONNECT_CLOUD;
    
propare_init_task_end:
    if (tmp) {
        free(tmp);
    }
    if (n_event != -1) {
        event_manager_post_event(n_event, NULL, 0, portMAX_DELAY);
    }
    if (dev_cert_url) {
        free(dev_cert_url);
    }
}


#define URL_SIZE_MAX                1024
#define CERT_SIZE_MAX               1024

static int public_config_process(unsigned char *response, int len, void *params)
{
    int ret = HAL_OK;
    cJSON *root = NULL;
    
    hal_log_debug("public_config_process buf len %d", len);

    root = cJSON_ParseWithLengthOpts((const char *)response, len, NULL, 0);
    if (root == NULL || !cJSON_IsObject(root)) {
        hal_log_err("Failed to parse JSON");
        ret = -HAL_ERR_FAIL;
        goto post_public_config_cb_end;
    }

    cJSON *code = cJSON_GetObjectItem(root, "code");
    if ( code == NULL || !cJSON_IsString(code) ) {
        hal_log_err("Failed to get code field");
        ret = -HAL_ERR_FAIL;
        goto post_public_config_cb_end;
    }

    if ( !code->valuestring || 
        strncasecmp(code->valuestring, "SUCCESS", strlen(code->valuestring)) != 0 ) {
        hal_log_err("Post config the url isn't SUCCESS, it's %s", code->valuestring);
        ret = -HAL_ERR_FAIL;
        goto post_public_config_cb_end;
    }

    cJSON *data = cJSON_GetObjectItem(root, "data");
    if (data == NULL || !cJSON_IsObject(data)) {
        hal_log_err("Failed to get data field");
        ret = -HAL_ERR_FAIL;
        goto post_public_config_cb_end;
    }    

    cJSON *accesspoint_url = cJSON_GetObjectItem(data, ACCESSPOINT_URL);
    if (!accesspoint_url || !cJSON_IsString(accesspoint_url) 
        || !accesspoint_url->valuestring) {
        hal_log_err("Failed to get accesspoint url field");
        ret = -HAL_ERR_FAIL;
        goto post_public_config_cb_end;
    }

    if (set_info_by_key(KV_ACCESS_POINT_URL, 
            accesspoint_url->valuestring, strlen(accesspoint_url->valuestring)) != 0) {
        hal_log_err("Save the accesspont url to flash error.");
        ret = -HAL_ERR_FAIL;
        goto post_public_config_cb_end;
    }  

    cJSON *cert_url_obj = cJSON_GetObjectItem(data, CERT_URL);
    if ( !cert_url_obj || !cJSON_IsString(cert_url_obj) ||
        !cert_url_obj->valuestring )  {
            hal_log_err("Failed to get cert url field");
        ret = -HAL_ERR_FAIL;
        goto post_public_config_cb_end;
    }
    if (params) {
        char **dev_url = (char **)params;
        *dev_url = strdup(cert_url_obj->valuestring);
        hal_log_debug("Save the cert url: %s", *dev_url);
    }    

    ret = HAL_OK;

post_public_config_cb_end:

    if (root)  
        cJSON_Delete(root);

    return ret;
}

static int request_public_config(char *url, char **devcert_url)
{
    int ret = HAL_OK;
    char *_t_url = NULL;
    if (!url) {
        _t_url = (char *)malloc(URL_SIZE_MAX);
        if (!_t_url) {
            hal_log_err("OOM at alloc(%d) buffer in request public config.", URL_SIZE_MAX);
        }
        if (get_info_by_key(KV_CONFIG_REQUEST_URL, _t_url, URL_SIZE_MAX)  != HAL_OK) {
            hal_log_warn("Get public configure url error.");
            ret = HAL_ERR_FAIL;
            goto request_public_config_end;
        }
    }

    ret = color_default_request(url?url:_t_url, CONFIG_POST_BODY, NULL, public_config_process, (void *)devcert_url);

request_public_config_end:
    if (_t_url) {
        free(_t_url);
    }

    return ret;
}

static int request_cert_process(unsigned char *response, int len, void *params)
{
    cJSON *root = NULL;
    int ret = HAL_ERR_OK;
    
    root = cJSON_ParseWithLengthOpts((const char *)response, len, NULL, 0);
    if (root == NULL || !cJSON_IsObject(root)) {
        hal_log_err("Failed to parse JSON");
        ret = -HAL_ERR_FAIL;
        goto request_cert_process_end;
    }

    cJSON *code = cJSON_GetObjectItem(root, "code");
    if (code == NULL || !cJSON_IsString(code)) {
        hal_log_err("Failed to get code field");
        ret = -HAL_ERR_FAIL;
        goto request_cert_process_end;
    }

    const char *code_value = cJSON_GetStringValue(code);
    if (strcmp(code_value, "SUCCESS") != 0) {
        hal_log_err("Response code is not SUCCESS: %s", code_value);
        ret = -HAL_ERR_FAIL;
        goto request_cert_process_end;  
    }

    cJSON *data = cJSON_GetObjectItem(root, "data");
    if (data == NULL || !cJSON_IsObject(data)) {
        hal_log_err("Failed to get data field");
        ret = -HAL_ERR_FAIL;
        goto request_cert_process_end;
    }
    
    cJSON *did = cJSON_GetObjectItem(data, "did");
    if ( !did || !cJSON_IsString(did) || !did->valuestring ) {
        hal_log_err("Failed to get did field");
        ret = -HAL_ERR_FAIL;
        goto request_cert_process_end;
    }

    cJSON *device_cert = cJSON_GetObjectItem(data, "deviceCertificate");
    if ( !device_cert  || !cJSON_IsString(device_cert) || !device_cert->valuestring) {
        hal_log_err("Failed to get deviceCertificate field");
        ret = -HAL_ERR_FAIL;
        goto request_cert_process_end;
    }

    cJSON *private_key = cJSON_GetObjectItem(data, "privateKey");
    if ( !private_key || !cJSON_IsString(private_key) || !private_key->valuestring) {
        hal_log_err("Failed to get privateKey field");
        ret = -HAL_ERR_FAIL;
        goto request_cert_process_end;
    }

    if (global_did_set(did->valuestring) != HAL_OK) {
        hal_log_err("Failed to save did field");
        ret = -HAL_ERR_FAIL;
        goto request_cert_process_end;
    }

    if (set_info_by_key(KV_DEV_CERT, device_cert->valuestring, strlen(device_cert->valuestring)+1) != HAL_OK) {
        hal_log_err("Failed to save cert field");
        ret = -HAL_ERR_FAIL;
        goto request_cert_process_end;
    }

    if (set_info_by_key(KV_DEV_PRIVATE_KEY, private_key->valuestring, strlen(private_key->valuestring)+1) != HAL_OK) {
        hal_log_err("Failed to save cert field");
        ret = -HAL_ERR_FAIL;
        goto request_cert_process_end;
    }

    hal_log_info("Certificate retrieval completed successfully");
    ret = HAL_OK;

request_cert_process_end:
    
    if (root)
        cJSON_Delete(root);

    hal_log_info("Certificate retrieval completed successfully.....");
    return ret;
}

static int request_dev_cert(const char *token, char *url)
{
    if (!token || !url ) {
        return HAL_ERR_INVALID_ARG;
    }
    int ret = HAL_ERR_OK;

    char *body = (char *)malloc(CERT_SIZE_MAX);
    if (!body) {
        hal_log_err("OOM at alloc(%d) cert buffer request cert.", CERT_SIZE_MAX);
        ret = HAL_ERR_NO_MEM;
        goto request_dev_cert_end;
    }

    memset(body, 0x00, CERT_SIZE_MAX);
    CERT_POST_BODY(body, CERT_SIZE_MAX, token);
    ret = color_default_request(url, body, NULL, request_cert_process, NULL);

    hal_log_debug(">>>> request dev cert end result: %d.", ret);

request_dev_cert_end:
    if (body) {
        free(body);
    }

    return ret;
}
