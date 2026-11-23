/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef _OPUS_ENCODEC_DECODEC_H
#define _OPUS_ENCODEC_DECODEC_H

QueueHandle_t opus_get_encodec_queue();

int opus_decodec_frame(uint8_t *data, int len);
void opus_decodec_reset();

int opus_encode_pcm(uint8_t *pcm, int len);

int opus_encode_pcm_reset();
void opus_encodec_queue_reset();


void opus_deinit();
int opus_init();

int opus_encode_start();
int opus_encode_stop();

int opus_decode_start();
int opus_decode_stop();

int opus_get_decode_count();

#endif
