/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef _JOYINSIDE_GLOBAL_H
#define _JOYINSIDE_GLOBAL_H

#include <stdbool.h>

#include "joyinside_timer.h"

//#define USE_TEST_PID 1

typedef enum  {
    JOYINSIDE_SYSTEM_STATUS_WAIT_UART_INFO,                 //APPID+ACCESSKEY+ACCESSSECERT+PID
    JOYINSIDE_SYSTEM_STATUES_NOT_CONFIG,                    //Not Configure
    JOYINSIDE_SYSTEM_STATUES_CONFIGED_NOT_WIFI,
    JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_AND_INIT,
    JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_NOT_CLOUD,
    JOYINSIDE_SYSTEM_STATUES_CONFIGED_WIFIED_CLOUDED,
    JOYINSIDE_SYSTEM_STATUES_NOT_WORK = 0xFE,
    JOYINSIDE_SYSYTEM_STATUES_UNKONW = 0xFF,
}system_status_t;

typedef struct {
    char *did;
    system_status_t state;
    char *token;
    int fisrt;
    
    //bool multi_dialogue;
    bool full_duplex; //全双工模式
    
    int persistent_dialogue;   //连续对话时，对话超时时间

    bool voice_wakeup;
    bool nearby_wakeup;

    bool speaker_enable;
    bool mic_enable;

    int chat_timeout_sec;
    
    bool audio_enable;
    bool audio_tts_enable;

    bool chat;

    bool mic_capture;
    
    joyinside_timer_t *chat_timer;

    int notify_voice_num;

    int run_mode;

}joyinside_global_t;

extern joyinside_global_t *_global;


bool chat_full_duplex_set(bool enable);

bool chat_full_duplex_get();
bool chat_persistent_dialogue_set(int sec);

int chat_persistent_dialogue_get();

bool chat_status_get();
void chat_status_set(bool chat);

bool chat_capture_set(bool);
bool chat_capture_get();

char *did_get();
int did_set(char *did);

char *cert_token_get();
int cert_token_set(char *token);
void cert_token_release();
int system_status_get();
void system_status_set(int status);

bool audio_enable_get();
void audio_enable_set(bool);
bool mic_enable_get();
void mic_enable_set(bool enable);
bool speaker_enable_get();
void speaker_enable_set(bool enable);

void audio_tts_enable_set(bool enable);
bool audio_tts_enable_get();

bool voice_wakeup_get();
bool voice_wakeup_set(bool enable);
bool voice_wakeup_nearby_get();
bool voice_wakeup_nearby_set(bool enable);

void audio_tts_enable_set(bool enable);
bool audio_tts_enable_get();

void joyinside_set_vol(int);

void reset_chat_wakeup_timer();
void reset_chat_timer_by_persistent();

#endif
