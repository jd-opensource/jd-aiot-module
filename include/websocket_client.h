#ifndef WEBSOCKET_CLIENT_H
#define WEBSOCKET_CLIENT_H

#include "esp_websocket_client.h"
#include "esp_log.h"
#include "esp_system.h"
#include "app_events.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief WebSocket客户端配置参数
 */
typedef struct {
    const char *uri;           // WebSocket服务器URI
    const char *cert_pem;      // SSL证书(可选)
    bool ssl_enable;           // 是否启用SSL
    bool skip_cert_verify;     // 是否跳过证书验证
    bool use_global_ca_store;  // 是否使用全局CA存储
    const char *cert_path;     // 证书文件路径(可选)
    uint32_t reconnect_timeout_ms;  // 重连超时时间(ms)
    uint32_t network_timeout_ms;    // 网络超时时间(ms)
    bool auto_reconnect;           // 是否自动重连
} websocket_client_config_t;

/**
 * @brief 初始化并启动WebSocket客户端
 * 
 * @param config WebSocket客户端配置
 * @return esp_err_t 返回初始化结果
 */
esp_err_t websocket_client_init(websocket_client_config_t *config);

/**
 * @brief 发送文本数据到WebSocket服务器
 * 
 * @param data 要发送的文本数据
 * @param len 数据长度
 * @return esp_err_t 返回发送结果
 */
esp_err_t websocket_client_send_text(const char *data, int len);

/**
 * @brief 发送二进制数据到WebSocket服务器
 * 
 * @param data 要发送的二进制数据
 * @param len 数据长度
 * @return esp_err_t 返回发送结果
 */
esp_err_t websocket_client_send_binary(const void *data, int len);

/**
 * @brief 关闭并清理WebSocket客户端
 */
void websocket_client_cleanup(void);

/**
 * @brief 获取WebSocket连接状态
 * 
 * @return true WebSocket已连接
 * @return false WebSocket未连接
 */
bool websocket_client_is_connected(void);

void websocket_client_reconnect(void);

void websocket_client_stop(void);

void websocket_client_start(void);

#ifdef __cplusplus
}
#endif

#endif /* WEBSOCKET_CLIENT_H */