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
        // if (get_info_by_key(KV_CONFIG_REQUEST_URL, tmp, TMP_MAX_LEN) != HAL_OK) {
        //     hal_log_err("Get config request url error.");
        //     n_event = SYSTEM_EVENT_INFO_CHECK;//not find bind info, jump the info check
        //     goto propare_init_task_end;
        // }
        // // print_mem("init task");

        // if (request_public_config(tmp, &dev_cert_url) != HAL_OK ) {
        //     hal_log_err("Request public config error.");
        //     n_event = SYSTEM_EVENT_PREPARE_INIT;
        //     goto propare_init_task_end;
        // }

        hal_log_info("Request dev_cert_url: %s", dev_cert_url?dev_cert_url:"NULL");

        if (dev_cert_url && global_cert_token_get()) {
            hal_log_debug("Need to request dev cert.");
            if (request_dev_cert(global_cert_token_get(), dev_cert_url) != HAL_OK) {
                hal_log_err("Failed to request the dev cert");
                n_event = SYSTEM_EVENT_INFO_CHECK;
                goto propare_init_task_end;
            }
        } else {
            hal_log_err("not the dev_cert_url or token.");
            n_event = SYSTEM_EVENT_INFO_CHECK;//not find bind info, jump the info check
            goto propare_init_task_end;
        }

        // print_mem("init task2");
    }
    #if 0
    //request bot id
    if (get_info_by_key(KV_BOTID, tmp, TMP_MAX_LEN) != HAL_OK) {
        char accesskey_id[64] = {0x00}, accesskey_secert[64] = {0x00}, vendorid[32] = {0x00};
        if (get_info_by_key(KV_ACCESSKEY_ID, accesskey_id, sizeof(accesskey_id)) != HAL_OK) {
            hal_log_err("Get accesskey_id error.");
            n_event = SYSTEM_EVENT_INFO_CHECK; //not find bind info, jump the info check
            goto propare_init_task_end;
        }
        if (get_info_by_key(KV_ACCESSKEY_SECERT, accesskey_secert, sizeof(accesskey_secert)) != HAL_OK) {
            hal_log_err("Get accesskey_id error.");
            n_event = SYSTEM_EVENT_INFO_CHECK; //not find bind info, jump the info check
            goto propare_init_task_end;
        }
        if (get_info_by_key(KV_VENDORID, vendorid, sizeof(vendorid)) != HAL_OK ) {
            hal_log_err("Get accesskey_id error.");
            n_event = SYSTEM_EVENT_INFO_CHECK; //not find bind info, jump the info check
            goto propare_init_task_end;
        }
        
        if (request_botid(accesskey_id, accesskey_secert, global_get_did(), vendorid) != HAL_OK ) {
            hal_log_err("Request botid error.");
            n_event = SYSTEM_EVENT_PREPARE_INIT;
            goto propare_init_task_end;
        }
    }
    #endif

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
    int number;
    int json_len;
    char hex_len_str[16];
    int ret = HAL_OK;
    cJSON *root = NULL;
    char *json_str = NULL;
    
    hal_log_debug("public_config_process buf len %d", len);

    json_str = malloc(len);
    if (json_str == NULL) {
        hal_log_err("Failed to allocate memory for JSON string");
        ret = -HAL_ERR_NO_MEM;
        goto post_public_config_cb_end;
    }
    memset(json_str, 0x00, len);

    // 解析数据格式: 十六进制长度 + \r\n + JSON数据 + \r\n + 结束标志
    // int result = sscanf((const char *)response, "%15s\r\n%2047[^\r\n]\r\n%d", hex_len_str, json_str, &number);
    
    // if (result != 3) {
    //     hal_log_err("Failed to parse buffer format, expected 3 fields, got %d", result);
    //     ret = -HAL_ERR_FAIL;
    //     goto post_public_config_cb_end;
    // }
    
    // 将十六进制长度转换为十进制
    // json_len = (int)strtol(hex_len_str, NULL, 16);
    // hal_log_debug("Parsed hex length: %s -> %d bytes, JSON: %.100s...", hex_len_str, json_len, json_str);

    memcpy(json_str, response, len);
    json_len = len;

    // int actual_json_len = strlen(json_str);
    // if (actual_json_len != json_len) {
    //     hal_log_warn("JSON length mismatch: expected %d, actual %d", json_len, actual_json_len);
    //     json_len = actual_json_len;
    // }

    root = cJSON_ParseWithLengthOpts(json_str, json_len, NULL, 0);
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

    cJSON *botid_url_obj = cJSON_GetObjectItem(data, AI_DEVICE_REGISTER_URL);
    if (!botid_url_obj || !cJSON_IsString(botid_url_obj) || !botid_url_obj->valuestring) {
        hal_log_err("Failed to get botid url field");
        ret = -HAL_ERR_FAIL;
        goto post_public_config_cb_end;
    }

    if (set_info_by_key(KV_AI_BOTID_URL, 
            botid_url_obj->valuestring, strlen(botid_url_obj->valuestring)) != 0) {
        hal_log_err("Save the botid post url to flash error.");
        ret = -HAL_ERR_FAIL;
        goto post_public_config_cb_end;
    }

    cJSON *audio_config_obj = cJSON_GetObjectItem(data, AI_AUDIO_CONNECT_CONFIG);
    if (!audio_config_obj || !cJSON_IsString(audio_config_obj) || !audio_config_obj->valuestring) {
        hal_log_err("Failed to get botid url field");
        ret = -HAL_ERR_FAIL;
        goto post_public_config_cb_end;
    }

    if (global_audio_config_str_set(audio_config_obj->valuestring) != HAL_OK) {
        hal_log_err("Save the audio config to flash error.");
        ret = -HAL_ERR_FAIL;
        goto post_public_config_cb_end;
    }
    

    ret = HAL_OK;

post_public_config_cb_end:

    if (root)  
        cJSON_Delete(root);

    if (json_str) 
        free(json_str);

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
        heap_caps_free(_t_url);
    }

    return ret;
}

static int request_cert_process(unsigned char *response, int len, void *params)
{
    // print_mem("request_cert_process 1");
    // int number;
    // int json_len;
    // char hex_len_str[16] = {0x00};
    cJSON *root = NULL;
    int ret = HAL_ERR_OK;
    
    // char *json_str = (char *)malloc(len);
    // if (!json_str) {
    //     hal_log_err("Failed to allocate memory for JSON string");
    //     ret = -HAL_ERR_NO_MEM;
    //     goto request_cert_process_end;
    // }
    // // 解析数据格式: 十六进制长度 + \r\n + JSON数据 + \r\n + 结束标志
    // int result = sscanf((const char *)response, "%15s\r\n%2047[^\r\n]\r\n%d", hex_len_str, json_str, &number);
    // if (result != 3) {
    //     hal_log_err("Failed to parse buffer format, expected 3 fields, got %d", result);
    //     ret = -HAL_ERR_FAIL;
    //     goto request_cert_process_end;
    // }
    
    // // 将十六进制长度转换为十进制
    // json_len = (int)strtol(hex_len_str, NULL, 16);
    // hal_log_debug("Parsed hex length: %s -> %d bytes, JSON: %.30s...", hex_len_str, json_len, json_str);
    
    // // 验证JSON长度
    // int actual_json_len = strlen(json_str);
    // if (actual_json_len != json_len) {
    //     hal_log_warn("JSON length mismatch: expected %d, actual %d", json_len, actual_json_len);
    //     // 使用实际长度，但记录警告
    //     json_len = actual_json_len;
    // }

    // 解析JSON数据
    // root = cJSON_ParseWithLengthOpts(json_str, json_len, NULL, 0);
    root = cJSON_ParseWithLengthOpts((const char *)response, len, NULL, 0);
    if (root == NULL || !cJSON_IsObject(root)) {
        hal_log_err("Failed to parse JSON");
        ret = -HAL_ERR_FAIL;
        goto request_cert_process_end;
    }
    // print_mem("request_cert_process 2");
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
    
    // if (json_str) {
    //     free(json_str);
    // }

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

#include "ws_params.h"

#define BOTID_REGISTER_PAYLOAD_SIZE     64
#define BOTID_REGISTER_BASE64_MAX_SIZE  128

#define BOTID_REGISTER_BUFFER_SIZE      256
#define SIGNATURE_MAX_SIZE              32
#define SIGNATURE_BASE64_MAX_SIZE       128

#define BOTID_REGISTER_RECV_BUFFER_SIZE 1024


#define BOTID_REGISTER_JWT_HEADER   "{\"typ\":\"JWT\",\"alg\":\"HS256\"}"
#define BOTID_REGISTER_JWT_PAYLOAD(buf, len, did, timestamp) \
    snprintf(buf, len, "{\"did\":\"%s\",\"timestamp\": %llu}", did, timestamp);
#define BOTID_REGISTER_HEADER(buf, len, jwt) \
    snprintf(buf, len, "xiot-authorization: Bearer %s\r\nContent-Type: application/json\r\n", jwt);

#define FUNCTION_ID                     "xiot_ai_device_register"


int jwt_calculation(const char *did, const char *device_token, char *jwt_data)
{
    if (did == NULL || device_token == NULL) {
        hal_log_err("did or device_token is null");
        return -1;
    }

    uint64_t timestamp_s = hal_get_timestamp_sec();

    const char *jwt_header = BOTID_REGISTER_JWT_HEADER;

    size_t olen;
    char *header_base64 = base64url_encode((const unsigned char *)jwt_header, strlen(jwt_header), &olen);
    if (header_base64 == NULL) {
        hal_log_err("base64url_encode failed; data:%s", jwt_header);
    }

    char jwt_payload[BOTID_REGISTER_PAYLOAD_SIZE] = {0x00};
    int ret = BOTID_REGISTER_JWT_PAYLOAD(jwt_payload, BOTID_REGISTER_PAYLOAD_SIZE, did, timestamp_s);
    hal_log_debug("botid_register payload: %s", jwt_payload);
    if (ret >= BOTID_REGISTER_PAYLOAD_SIZE) {
        hal_log_err("buf(%d) is too small JWT PATLOAD(%d)", BOTID_REGISTER_PAYLOAD_SIZE, ret);
        return -1;
    }

    char *payload_base64 = base64url_encode((const unsigned char *)jwt_payload, strlen(jwt_payload), &olen);
    if (payload_base64 == NULL) {
        hal_log_err("base64url_encode failed; data:%s", jwt_payload);
    }

    char buff[BOTID_REGISTER_BUFFER_SIZE];
    ret = snprintf(buff, BOTID_REGISTER_BUFFER_SIZE, "%s.%s", header_base64, payload_base64);

    uint8_t output[SIGNATURE_MAX_SIZE];
    esp_err_t err = hmac_sha256_sign((const unsigned char *)device_token, strlen(device_token), (uint8_t *)buff, strlen(buff), output);
    if (err != ESP_OK) {
        hal_log_err("hmac_sha256_sign failed");
        goto exit;
    }

    char *signature_base64 = base64url_encode((const unsigned char *)output, sizeof(output), &olen);
    if (signature_base64 == NULL) {
        hal_log_err("base64url_encode failed; signature_base64");
    }
    hal_log_debug("signature_base64:%s", signature_base64);


    int len = strlen(buff);
    ret = snprintf(buff + len, BOTID_REGISTER_BUFFER_SIZE - len, ".%s", signature_base64);
    hal_log_debug("botid_register jwt: %s", buff);
    strcpy(jwt_data, buff);

    if (signature_base64) {
        free(signature_base64);
    }

exit:
    if (header_base64) {
        free(header_base64);
    }
    if (payload_base64) {
        free(payload_base64);
    }
    return 0;
}

static int request_botid_process(unsigned char *resoponse, int len, void *params)
{
    // int number;
    // int json_len;
    // char hex_len_str[16];
    cJSON *root = NULL;
    int ret = HAL_ERR_OK;
    
    // char *json_str = malloc(len);
    // if (json_str == NULL) {
    //     hal_log_err("Failed to allocate memory for json_str");
    //     ret = -HAL_ERR_NO_MEM;
    //     goto request_botid_process_end;
    // }

    // // 解析数据格式: 十六进制长度 + \r\n + JSON数据 + \r\n + 结束标志
    // int result = sscanf((const char *)resoponse, "%15s\r\n%2047[^\r\n]\r\n%d", hex_len_str, json_str, &number);
    
    // if (result != 3) {
    //     hal_log_err("Failed to parse buffer format, expected 3 fields, got %d", result);
    //     ret = -HAL_ERR_FAIL;
    //     goto request_botid_process_end;
    // }
    
    // // 将十六进制长度转换为十进制
    // json_len = (int)strtol(hex_len_str, NULL, 16);
    // hal_log_info("Parsed hex length: %s -> %d bytes, JSON: %.100s...", hex_len_str, json_len, json_str);

    // int actual_json_len = strlen(json_str);
    // if (actual_json_len != json_len) {
    //     hal_log_warn("JSON length mismatch: expected %d, actual %d", json_len, actual_json_len);
    //     json_len = actual_json_len;
    // }

    // root = cJSON_ParseWithLengthOpts(json_str, json_len, NULL, 0);
    root = cJSON_ParseWithLengthOpts((const char *)resoponse, len, NULL, 0);
    if (root == NULL || !cJSON_IsObject(root)) {
        hal_log_err("Failed to get did field");
        ret = -HAL_ERR_FAIL;
        goto request_botid_process_end;
    }

    cJSON *code = cJSON_GetObjectItem(root, "code");
    if (code == NULL || !cJSON_IsString(code)) {
        hal_log_err("Failed to get code field");
        ret = -HAL_ERR_FAIL;
        goto request_botid_process_end;
    }
    if (strcmp(cJSON_GetStringValue(code), "SUCCESS") != 0) {
        ret = -HAL_ERR_FAIL;
        goto request_botid_process_end;
    }

    cJSON *data = cJSON_GetObjectItem(root, "data");
    if (data == NULL || !cJSON_IsObject(data)) {
        hal_log_err("Failed to get data field");
        ret = -HAL_ERR_FAIL;
        goto request_botid_process_end;
    }

    cJSON *botid = cJSON_GetObjectItem(data, "botId");
    if (botid == NULL || !cJSON_IsString(botid) || !botid->valuestring) {
        hal_log_err("Failed to get botId field");
        ret = -HAL_ERR_FAIL;
        goto request_botid_process_end;
    }

    if (global_botid_set(botid->valuestring) != HAL_OK) {
        hal_log_err("Failed to save botid field");
        ret = -HAL_ERR_FAIL;
        goto request_botid_process_end;
    }

    hal_log_info("Botid retrieval completed successfully");
    ret = HAL_OK;

request_botid_process_end:

    if (root) {
        cJSON_Delete(root);
    }
    // if (json_str) {
    //     free(json_str);
    // }
    vTaskDelay(10000 / portTICK_PERIOD_MS);
    event_manager_post_event(SYSTEM_EVENT_XIOT_CLOUD_CONNECTED, NULL, 0, portMAX_DELAY);

    return ret;
}

int request_botid_login(char *url, const char *device_token)
{
    if (!device_token || !url) {
        return HAL_ERR_INVALID_ARG;
    }
    int ret = HAL_ERR_OK;
    
    char *header = (char *)malloc(BOTID_REGISTER_BUFFER_SIZE);

    const char *did = global_did_get();
    if (did == NULL) {
        hal_log_err("Failed to get device ID");
        return HAL_ERR_FAIL;
    }

    char jwt_data[BOTID_REGISTER_BUFFER_SIZE] = {0};
    ret = jwt_calculation(did, device_token, jwt_data);
    if (ret != 0) {
        ret = HAL_ERR_FAIL;
        goto request_botid_login_end;
    }
    BOTID_REGISTER_HEADER(header, BOTID_REGISTER_BUFFER_SIZE, jwt_data);

    ret = color_default_request(url, NULL, header, request_botid_process, NULL);

request_botid_login_end:

    if (header) {
        free(header);
    }

    return ret;
}