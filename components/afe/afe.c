/*
   Stub implementation for US673 UART codec mode.
   AFE functionality is handled by US673 chip via CIAS protocol.
*/
#include <stdint.h>
#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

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

void afe_enable(bool enable)
{
}

void afe_init(afe_status_cb_t status_cb, void *user_ptr)
{
}

void afe_finish()
{
}

void afe_vad_silence_time()
{
}

int get_afe_audio(char *buf, int len, int timeout_ms)
{
    return 0;
}

void afe_audio_reset()
{
}

int get_afe_data_size()
{
    return 0;
}

void afe_audio_enable()
{
}

void afe_audio_disable()
{
}

int afe_audio_event_clear()
{
    return 0;
}

int afe_audio_event_wait()
{
    return 0;
}

int afe_audio_event_wakeup()
{
    return 0;
}