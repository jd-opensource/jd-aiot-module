#ifndef _CIAS_OTA_H_
#define _CIAS_OTA_H_

#include <stdint.h>
#include <stdbool.h>

void us673_ota_start(uint32_t mcu_size);
void cias_ota_on_rx_frame(uint16_t cmd, const uint8_t *data, uint16_t len);
bool us673_ota_is_running(void);

#endif