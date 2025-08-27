#include "websocket_client.h"
#include "esp_log.h"
#include "esp_event.h"
#include "certificates.h"
#include "esp_tls.h"

#include <string.h>

static const char *TAG = "websocket_client";
static esp_websocket_client_handle_t client = NULL;
static bool s_is_connected = false;
static bool s_is_initialized = false;



// 声明事件基础
ESP_EVENT_DECLARE_BASE(APP_EVENTS);

static void websocket_event_handler(void *handler_args, esp_event_base_t event_base,
                                  int32_t event_id, void *event_data)
{
    esp_websocket_event_data_t *data = (esp_websocket_event_data_t *)event_data;
    
    switch (event_id) {
        case WEBSOCKET_EVENT_CONNECTED:
            ESP_LOGI(TAG, "WebSocket已连接");
            s_is_connected = true;
            esp_event_post(APP_EVENTS, APP_EVENT_WS_CONNECTED, NULL, 0, portMAX_DELAY);
            break;
            
        case WEBSOCKET_EVENT_DISCONNECTED:
            ESP_LOGI(TAG, "WebSocket已断开连接");
            s_is_connected = false;
            esp_event_post(APP_EVENTS, APP_EVENT_WS_DISCONNECTED, NULL, 0, portMAX_DELAY);
            break;
            
        case WEBSOCKET_EVENT_DATA:
            if (data->data_len > 0) {
                ESP_LOGI(TAG, "收到websocket数据长度: %d", data->data_len);
                
                // 创建事件数据结构
                app_event_ws_data_t event_data = {
                    .data = data->data_ptr,
                    .data_len = data->data_len,
                    .is_text = data->op_code == WS_TRANSPORT_OPCODES_TEXT
                };
                
                // 发送数据接收事件
                esp_event_post(APP_EVENTS, APP_EVENT_WS_DATA, 
                             &event_data, sizeof(app_event_ws_data_t), 
                             portMAX_DELAY);
            }
            break;
            
        case WEBSOCKET_EVENT_ERROR:
            ESP_LOGE(TAG, "WebSocket错误事件");
            ESP_LOGE(TAG, "SSL错误: %d", data->error_handle.esp_tls_last_esp_err);
            ESP_LOGE(TAG, "SSL mbedtls错误: %d", data->error_handle.esp_tls_stack_err);
            ESP_LOGE(TAG, "SSL mbedtls标志: 0x%x", data->error_handle.esp_tls_cert_verify_flags);
            esp_event_post(APP_EVENTS, APP_EVENT_WS_ERROR, NULL, 0, portMAX_DELAY);
            break;
            
        default:
            break;
    }
}

esp_err_t websocket_client_init(websocket_client_config_t *config)
{
    if (s_is_initialized) {
        ESP_LOGE(TAG, "WebSocket客户端已经初始化");
        return ESP_ERR_INVALID_STATE;
    }

    if (!config || !config->uri) {
        ESP_LOGE(TAG, "无效的WebSocket配置");
        return ESP_ERR_INVALID_ARG;
    }

    esp_websocket_client_config_t ws_cfg = {
        .uri = config->uri,
        .disable_auto_reconnect = !config->auto_reconnect,
        .reconnect_timeout_ms = config->reconnect_timeout_ms,
        .network_timeout_ms = config->network_timeout_ms,
    };

    if (config->ssl_enable) {
        ESP_LOGI(TAG, "启用SSL/TLS配置");
        ws_cfg.transport = WEBSOCKET_TRANSPORT_OVER_SSL;
        
        // 配置SSL/TLS选项
        ws_cfg.transport = WEBSOCKET_TRANSPORT_OVER_SSL;
        
        // 配置证书验证选项
        if (config->use_global_ca_store) {
            ESP_LOGI(TAG, "使用全局CA存储");
            ws_cfg.use_global_ca_store = true;
        } else {
            ESP_LOGI(TAG, "使用内置证书");
            ws_cfg.cert_pem = root_ca;  // 使用 GlobalSign Root CA - R3 根证书
            ws_cfg.cert_len = strlen(root_ca) + 1;  // 设置证书长度（包含结束符）
            ESP_LOGI(TAG, "根证书长度: %d", ws_cfg.cert_len);
        }
        
        // SSL验证设置
        ws_cfg.skip_cert_common_name_check = true;  // 启用证书通用名称检查
        
        ESP_LOGI(TAG, "SSL配置完成 - 验证设置: CN检查=%d", 
                 !ws_cfg.skip_cert_common_name_check);
    }

    client = esp_websocket_client_init(&ws_cfg);
    if (client == NULL) {
        ESP_LOGE(TAG, "WebSocket客户端初始化失败");
        return ESP_FAIL;
    }

    // 注册事件处理函数
    ESP_ERROR_CHECK(esp_websocket_register_events(client, WEBSOCKET_EVENT_ANY, websocket_event_handler, NULL));

    // 启动WebSocket客户端
    esp_err_t ret = esp_websocket_client_start(client);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "WebSocket客户端启动失败");
        esp_websocket_client_destroy(client);
        client = NULL;
        return ret;
    }

    s_is_initialized = true;
    ESP_LOGI(TAG, "WebSocket客户端初始化成功");
    return ESP_OK;
}

esp_err_t websocket_client_send_text(const char *data, int len)
{
    if (!s_is_initialized || !s_is_connected) {
        ESP_LOGE(TAG, "WebSocket未连接");
        return ESP_ERR_INVALID_STATE;
    }
    //ESP_LOGE(TAG, "Send text len: %d", len);
    esp_err_t ret = esp_websocket_client_send_text(client, data, len, portMAX_DELAY);
    if (ret < 0) {
        ESP_LOGE(TAG, "发送文本数据失败: %d", ret);
    }
    //ESP_LOGE(TAG, "Send text len: %d end", len);
    return ret;
}

esp_err_t websocket_client_send_binary(const void *data, int len)
{
    if (!s_is_initialized || !s_is_connected) {
        ESP_LOGE(TAG, "WebSocket未连接");
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t ret = esp_websocket_client_send_bin(client, data, len, portMAX_DELAY);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "发送二进制数据失败");
    }
    return ret;
}

void websocket_client_cleanup(void)
{
    if (!s_is_initialized) {
        return;
    }

    if (client) {
        esp_websocket_client_stop(client);
        esp_websocket_client_destroy(client);
        client = NULL;
    }

    s_is_initialized = false;
    s_is_connected = false;
    ESP_LOGI(TAG, "WebSocket客户端已清理");
}

bool websocket_client_is_connected(void)
{
    return s_is_connected && s_is_initialized;
}

void websocket_client_reconnect(void)
{
    esp_websocket_client_stop(client);
    esp_websocket_client_start(client);
}

void websocket_client_stop(void)
{
    s_is_connected = false;
    esp_websocket_client_stop(client);
}

void websocket_client_start(void)
{
    esp_websocket_client_start(client);
    s_is_connected = true;
}