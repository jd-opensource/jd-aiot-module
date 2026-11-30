/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "esp_err.h"
#include "esp_gmf_pipeline.h"
#include "av_processor_type.h"

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

esp_err_t av_processor_audio_info_validate(const av_processor_audio_info_t *info, const char *name);
int av_processor_audio_bytes_per_sample(int bits);
int av_processor_audio_bytes_per_frame(int bits, int channels);
esp_err_t av_processor_pipeline_set_dest_rate_if_present(esp_gmf_pipeline_handle_t pipe, const char *el_name,
                                                         int rate);
esp_err_t av_processor_pipeline_set_dest_channel_if_present(esp_gmf_pipeline_handle_t pipe, const char *el_name,
                                                            int channel);
esp_err_t av_processor_pipeline_set_dest_bits_if_present(esp_gmf_pipeline_handle_t pipe, const char *el_name,
                                                         int bits);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
