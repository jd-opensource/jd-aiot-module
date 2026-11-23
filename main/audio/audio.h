/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef _J_AUIOD_H
#define _J_AUDIO_H

#include <stdint.h>

#include <stdbool.h>

#include "audio_processor.h"

void audio_finish();
int audio_init(int run_level);

bool app_audio_play_prompt_wav(const char *uri);
bool app_audio_play(uint8_t *bin, int len);
bool app_audio_play_mp3(const char *uri);
bool app_audio_stop_mp3();
audio_play_state_t app_audio_mp3_state();

void app_audio_pcm_out_reset();

void app_audio_play_reset();
void app_audio_record_reset();
bool app_audio_promppt_playing_get();
//#define app_audio_play_prompt_wav app_audio_play_prompt_wav

void app_audio_mp3_feed(uint8_t *data, int len);

#endif