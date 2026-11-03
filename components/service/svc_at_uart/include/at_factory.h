/* 产测 AT 命令（0x0Fxx），与普通命令分文件维护。 */

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

void at_factory_dispatch(uint16_t action_id, const uint8_t *payload, uint16_t len);

#ifdef __cplusplus
}
#endif
