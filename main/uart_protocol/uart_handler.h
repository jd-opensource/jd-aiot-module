#ifndef __UART_PROTOCOL_H__
#define __UART_PROTOCOL_H__

#ifdef __cplusplus
extern "C" {
#endif

void uart_init(void);

void uart_recive_handler(void);

void uart_test_send_data(const uint8_t *data, uint16_t length);

#ifdef __cplusplus
}
#endif

#endif