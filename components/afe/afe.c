/*
   Stub implementation for US673 UART codec mode.
   AFE functionality is handled by US673 chip via CIAS protocol.
*/
#include <stdint.h>

#include "joyinside_log.h"
#include "afe.h"

static uint8_t _g_talk_status = 0;

int get_talk_status()
{
    return _g_talk_status;
}

void set_talk_status(uint16_t talk)
{
    joyinside_log_info(">>>>>>>>set talk status: %d", talk);
    _g_talk_status = talk ? 1 : 0;
}