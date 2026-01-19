#ifndef __XMODEM_H__
#define __XMODEM_H__

#include <stdint.h>

typedef enum {
    SOH = 0x01,
    EOT = 0x04,
    ACK = 0x06,
    NACK = 0x15,
    ETB = 0x17,
    CAN = 0x18,
    CTRL_Z = 0x1A,
    CRC16 = 0x43
} xmodem_control_characters_t;

#define XMODEM_BLOCK_SIZE   128

typedef struct {
    uint8_t preamble;
    uint8_t id;
    uint8_t id_complement;
    uint16_t crc;
} xmodem_packet_t;

uint8_t xmodem_calculate_crc(const uint8_t *data, const uint32_t size, uint16_t *result);


#endif