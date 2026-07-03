#ifndef __UART_FACTORY_H__
#define __UART_FACTORY_H__

#include <stdint.h>


void uart_factory_initialize(uint8_t *payload, uint16_t payload_len, void *user_data);

void uart_factory_wifi_info(uint8_t *payload, uint16_t payload_len, void *user_data);

void uart_read_version(uint8_t *payload, uint16_t payload_len, void *user_data);

void uart_read_wifi_status(uint8_t *payload, uint16_t payload_len, void *user_data);

void uart_factory_rapid_test_cmd(uint8_t *payload, uint16_t payload_len, void *user_data);

// 产测放音: payload[0] = 0停止 / 1播1kHz信号 / 2播静音(测底噪)
void uart_factory_audio_test(uint8_t *payload, uint16_t payload_len, void *user_data);

#endif