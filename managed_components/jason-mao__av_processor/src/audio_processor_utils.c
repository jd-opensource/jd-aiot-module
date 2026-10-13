/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <inttypes.h>
#include "esp_log.h"
#include "esp_gmf_rate_cvt.h"
#include "esp_gmf_ch_cvt.h"
#include "esp_gmf_bit_cvt.h"
#include "audio_processor_utils.h"

static const char *TAG = "AV_PROCESSOR_UTILS";

esp_err_t av_processor_audio_info_validate(const av_processor_audio_info_t *info, const char *name)
{
    if (info == NULL || info->sample_rate == 0 || info->sample_bits == 0 || info->channels == 0) {
        ESP_LOGE(TAG, "Invalid %s audio info: rate=%" PRIu32 ", bits=%u, channels=%u",
                 name ? name : "io", info ? info->sample_rate : 0,
                 info ? info->sample_bits : 0, info ? info->channels : 0);
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

int av_processor_audio_bytes_per_sample(int bits)
{
    return bits / 8;
}

int av_processor_audio_bytes_per_frame(int bits, int channels)
{
    return av_processor_audio_bytes_per_sample(bits) * channels;
}

esp_err_t av_processor_pipeline_set_dest_rate_if_present(esp_gmf_pipeline_handle_t pipe, const char *el_name,
                                                         int rate)
{
    esp_gmf_obj_handle_t rate_cvt = NULL;
    esp_err_t ret = esp_gmf_pipeline_get_el_by_name(pipe, el_name, &rate_cvt);
    if (ret == ESP_OK && rate_cvt) {
        ret = esp_gmf_rate_cvt_set_dest_rate(rate_cvt, rate);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Failed to set rate converter destination rate");
            return ESP_FAIL;
        }
    }
    return ESP_OK;
}

esp_err_t av_processor_pipeline_set_dest_channel_if_present(esp_gmf_pipeline_handle_t pipe, const char *el_name,
                                                            int channel)
{
    esp_gmf_element_handle_t ch_cvt = NULL;
    esp_err_t ret = esp_gmf_pipeline_get_el_by_name(pipe, el_name, &ch_cvt);
    if (ret == ESP_OK && ch_cvt) {
        ret = esp_gmf_ch_cvt_set_dest_channel(ch_cvt, channel);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Failed to set channel converter channels");
            return ESP_FAIL;
        }
    }
    return ESP_OK;
}

esp_err_t av_processor_pipeline_set_dest_bits_if_present(esp_gmf_pipeline_handle_t pipe, const char *el_name,
                                                         int bits)
{
    esp_gmf_element_handle_t bit_cvt = NULL;
    esp_err_t ret = esp_gmf_pipeline_get_el_by_name(pipe, el_name, &bit_cvt);
    if (ret == ESP_OK && bit_cvt) {
        ret = esp_gmf_bit_cvt_set_dest_bits(bit_cvt, bits);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Failed to set bit converter bits");
            return ESP_FAIL;
        }
    }
    return ESP_OK;
}
