#ifndef __UART_PROTOCOL_H__
#define __UART_PROTOCOL_H__

#include <stdint.h>
#include <stdbool.h>
#include "protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PROTOCOL_PAYLOAD_MAX_SZIE               (512)

typedef enum {
    ERROR_NONE = 0,
    ERROR_INVALID_FRAME,
    ERROR_INVALID_ACTION,
    ERROR_INVALID_DATA,
    ERROR_CHECKSUM,
    ERROR_SYSTEM
} error_code_t;


typedef void (*uart_rsp_cb_t)(uint8_t *payload, uint16_t payload_len, void *user_data);
typedef struct {
    uint16_t action_id;
    uint16_t rsp_action_id;
    uint8_t payload[PROTOCOL_PAYLOAD_MAX_SZIE];
    uint16_t payload_len;
    uint32_t timeout_ms;
    uart_rsp_cb_t rsp_cb;
    void *user_data;
} uart_cmd_t;




void uart_init(void);

void uart_handler(void);

bool uart_transceiver_send(uart_cmd_t *cmd);

bool uart_protocol_raw_send(uint16_t action_id, uint8_t *payload, uint16_t payload_len);
bool uart_protocol_send(uint16_t action_id, uint16_t rsp_action_id, uint8_t *payload, uint16_t payload_len, uint32_t timeout_ms, uart_rsp_cb_t rsp_cb, void *user_data);

#ifdef __cplusplus
}
#endif

#endif