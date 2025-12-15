#ifndef __UART_FACTORY_H__
#define __UART_FACTORY_H__

#include <stdint.h>

#define UART_FACTORY_QUERY_WRITE_WIFI_INFO          (0x0309)    // 下发WiFi热点信息
#define UART_FACTORY_QUERY_READ_PID                 (0x0115)    // 读取PID
#define UART_FACTORY_QUERY_READ_VERSION             (0x0305)    // 读取版本号
#define UART_FACTORY_QUERY_READ_WIFI_STATUS         (0x0330)    // 读取WiFi状态

#define UART_FACTORY_RESPONSE_WRITE_WIFI_INFO       (0x8309)
#define UART_FACTORY_RESPONSE_READ_PID              (0x8115)
#define UART_FACTORY_RESPONSE_READ_VERSION          (0x8305)
#define UART_FACTORY_RESPONSE_READ_WIFI_STATUS      (0x8330)

int uart_factory_process(const int action_id, const uint8_t *payload, size_t payload_len);

void uart_factory_write_wifi_info_rsp(int status);

void uart_factory_read_pid_rsp(void);

void uart_factory_read_version_rsp(void);

void uart_factory_read_wifi_status_rsp(void);

#endif