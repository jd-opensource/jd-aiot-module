/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include <stdio.h>
#include <stdlib.h>

#include <stdbool.h>
#include <string.h>
#include <strings.h>

#include "joyinside_global.h"

#include "dev_info.h"

#include "joyinside_err.h"
#include "joyinside_log.h"

#include "protocol.h"

#include "board.h"

#include "lat_probe.h"

joyinside_global_t *_global = NULL;

bool chat_full_duplex_set(bool enable)
{
    if (!_global) {
        return false;
    }

    if (_global->full_duplex  == enable) {
        return true;
    }

    if (set_info_by_key(JOYINSIDE_KV_CHAT_FULL_DUPLEX, 
        (char *)&enable, sizeof(bool)) == JOYINSIDE_OK) {
        _global->full_duplex = enable;
    }

    return true;
}

bool chat_full_duplex_get()
{
    return _global?_global->full_duplex:false;
}

bool chat_persistent_dialogue_set(int sec)
{
    if (!_global) {
        return false;
    }

    if (_global->persistent_dialogue  == sec) {
        return true;
    }

    if (set_info_by_key(jOYINSIDE_KV_CHAT_PERSISTENT_DIALOGUE, 
        (char *)&sec, sizeof(int)) == JOYINSIDE_OK) {
        _global->persistent_dialogue = sec;
    }

    return true;
}

#define PERSISTENT_DIALOGUE_SEC 15

int chat_persistent_dialogue_get()
{
    return _global?_global->persistent_dialogue:PERSISTENT_DIALOGUE_SEC;
}

bool chat_status_get() {
    return _global?_global->chat:false;
}

bool voice_wakeup_get()
{
    return _global?_global->voice_wakeup:false;
}

bool voice_wakeup_set(bool enable)
{
    if (!_global) {
        return false;
    }

    if (_global->voice_wakeup  == enable) {
        return true;
    }

    if (set_info_by_key(JOYINSIDE_KV_VOICE_WAKEUP, 
        (char *)&enable, sizeof(bool)) == JOYINSIDE_OK) {
        _global->voice_wakeup = enable;
    }

    return true;
}

bool voice_wakeup_nearby_get()
{
    return _global?_global->nearby_wakeup:false;
}

bool voice_wakeup_nearby_set(bool enable)
{
    if (!_global) {
        return false;
    }

    if (_global->nearby_wakeup  == enable) {
        return true;
    }

    if (set_info_by_key(JOYINSIDE_KV_NEAEBY_WAKEUP, 
        (char *)&enable, sizeof(bool)) == JOYINSIDE_OK) {
        _global->nearby_wakeup = enable;
    }

    return true;
}

void chat_status_set(bool chat) 
{
    if (!_global) {
        return;
    }
    if (chat != _global->chat) {
        protocol_write_talk_status(chat);    
    }
    _global->chat = chat;
    return;
}

#if 0
#define CHAT_TIMEOUT 30

int chat_timeout_get()
{
    return _global?_global->chat_timeout_sec:CHAT_TIMEOUT;
}

bool chat_timeout_set(int sec)
{
    if (!_global) {
        return false;
    }

    if (_global->chat_timeout_sec  == sec) {
        return true;
    }

    if (set_info_by_key(jOYINSIDE_KV_CHAT_TIMEOUT, 
        (char *)&sec, sizeof(int)) == JOYINSIDE_OK) {
        _global->chat_timeout_sec = sec;
        return true;
    }

    return false;
}
#endif

bool chat_capture_set(bool enable)
{
    if (!_global) {
        return false;
    }
    joyinside_log_debug(">>>>mic caputre set: %s", enable?"true":"false");
#if CONFIG_TD_ENABLE_DEBUG_LOG

    if (enable && !_global->mic_capture) {
        lat_mark_capture_open();
    }
#endif
    _global->mic_capture = enable;
    return true;
}

bool chat_capture_get()
{
    return _global?_global->mic_capture:false;
}

char *did_get()
{
    if (!_global) {
        return NULL;
    }

    if (_global->did) 
        return _global->did;
    
    char did[32] = {0x00};
    if (get_info_by_key(JOYINSIDE_KV_DEV_DID, did, sizeof(did)) == JOYINSIDE_OK) {
        _global->did = strdup(did);
    }

    return _global->did;
}

int did_set(char *did)
{
    if (!did) {
        return JOYINSIDE_ERR_INVALID_ARG;
    }
    char *old_did = did_get();
    if (did && old_did && 
        (strlen(did) == strlen(old_did)) && 
        (strncmp(old_did, did, strlen(did)) == 0)) {
        return JOYINSIDE_OK;
    }

    if (_global) {
        if ( _global->did ) {
            free(_global->did);
            _global->did = NULL;
        }
        _global->did = strdup(did);
    }
    return set_info_by_key(JOYINSIDE_KV_DEV_DID, did, strlen(did));
}

char *cert_token_get()
{
    if (_global) {
        return _global->token;
    }
    return NULL;
}

int cert_token_set(char *token)
{
    if (!token) {
        return JOYINSIDE_ERR_INVALID_ARG;
    }
    if (!_global) {
        return JOYINSIDE_ERR_NOT_INIT;
    }
    if (_global->token) {
        free(_global->token);
        _global->token = NULL;
    }
    _global->token = strdup(token);
    return JOYINSIDE_OK;
}

void cert_token_release()
{
    if (_global && _global->token) {
        free(_global->token);
        _global->token = NULL;
    }
    return;
}

int system_status_get()
{
    return _global?_global->state:0xFF;
}

void system_status_set(int status)
{
    if (_global && _global->state != status) {
        joyinside_log_info("System status: %d", status);
        _global->state = status;
        protocol_write_model_status(NULL, 0, NULL);
    }
}

bool audio_enable_get() {
    return _global?_global->audio_enable:true;
}

void audio_enable_set(bool enable)
{
    if (!_global || _global->audio_enable == enable) {
        return;
    }

    _global->audio_enable = enable;
    board_enable(enable);
    set_info_by_key(JOYINSIDE_KV_AUDIO_ENABLE, (char *)&enable, sizeof(enable));
}

bool mic_enable_get()
{
    return _global?_global->mic_enable:true;
}

void mic_enable_set(bool enable)
{
    if (!_global || _global->mic_enable == enable) {
        return;
    }
    _global->mic_enable = enable;
    board_enable_input(enable);
    set_info_by_key(JOYINSIDE_KV_MIC_ENABLE, (char *)&enable, sizeof(enable));
    return;
}

bool speaker_enable_get()
{
    return _global?_global->speaker_enable:true;
}

void speaker_enable_set(bool enable)
{
    if (!_global || _global->speaker_enable == enable) {
        return;
    }
    _global->speaker_enable = enable;
    board_enable_output(enable);
    set_info_by_key(JOYINSIDE_KV_SPEAKER_ENABLE, (char *)&enable, sizeof(enable));
    return;
}

void audio_tts_enable_set(bool enable)
{
    if (_global) {
        _global->audio_tts_enable = enable;
    }
    set_info_by_key(JOYINSIDE_KV_JOYINSIDE_AUDIO_TTS_ENABLE, (char *)&enable, sizeof(enable));
    return;
}

bool audio_tts_enable_get()
{
    return _global?_global->audio_tts_enable:false;
}

void joyinside_set_vol(int vol)
{
    if (set_info_by_key(JOYINSIDE_KV_DEV_VOL, (char *)&vol, sizeof(int)) == JOYINSIDE_OK) {
        //esp_audio_set_play_vol(vol);
        board_set_output_volume(vol);
    }
}

#define CHAT_WAKEUP_TIME_SEC 30

void reset_chat_wakeup_timer()
{
    if(_global->chat_timer && chat_status_get()) {
        joyinside_timer_reset(_global->chat_timer, CHAT_WAKEUP_TIME_SEC * 1000); 
    }
}

void reset_chat_timer_by_persistent()
{
    if(_global->chat_timer && chat_status_get() && _global->persistent_dialogue > 0) {
        joyinside_timer_reset(_global->chat_timer, _global->persistent_dialogue * 1000); 
    }
}
