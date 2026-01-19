#include <stdbool.h>
#include <string.h>
#include "xmodem.h"

uint8_t xmodem_calculate_crc(const uint8_t *data, const uint32_t size, uint16_t *result)
{
    uint16_t crc = 0;
    uint32_t count = size;
    uint8_t status = false;
    uint8_t i = 0;

    if (data != 0 && result != 0) {
        status = true;

        while (count-- > 0) {
            crc = crc ^ (uint16_t) *data << 8;
            data++;
            i = 8;

            do {
                if (0x8000 & crc) {
                    crc = crc << 1 ^ 0x1021;
                } else {
                    crc = crc << 1;
                }
            } while (--i > 0);
        }

        *result = crc;
    }
    return status;
}