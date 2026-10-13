/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * Auto-generated device configuration file
 * DO NOT MODIFY THIS FILE MANUALLY
 *
 * See LICENSE file for details.
 */

#include <stdlib.h>
#include "esp_board_device.h"
#include "dev_audio_codec.h"
#include "dev_button.h"
#include "dev_display_lcd.h"

// Device configuration structures
const static dev_audio_codec_config_t esp_bmgr_audio_adc_cfg = {
    .name = "audio_adc",
    .chip = "internal",
    .type = "audio_codec",
    .data_if_type = 1,
    .adc_enabled = true,
    .adc_max_channel = 0,
    .adc_channel_mask = 0x3,
    .adc_channel_labels = "",
    .adc_init_gain = 0,
    .dac_enabled = false,
    .dac_max_channel = 0,
    .dac_channel_mask = 0x0,
    .dac_init_gain = 0,
    .pa_cfg = {
        .name = NULL,
        .port = 0,
        .active_level = 0,
        .gain = 0.0,
    },
    .i2c_cfg = {
        .name = NULL,
        .port = 0,
        .address = 0,
        .frequency = 0,
    },
    .i2s_cfg = {
        .name = NULL,
        .port = 0,
        .clk_src = 0,
        .tx_aux_out_io = -1,
        .tx_aux_out_line = 0,
        .tx_aux_out_invert = false,
    },
    .adc_cfg = {
        .sample_rate_hz = 16000,
        .max_store_buf_size = 1024,
        .conv_frame_size = 256,
        .conv_mode = ADC_CONV_SINGLE_UNIT_1,
        .format = ADC_DIGI_OUTPUT_FORMAT_TYPE2,
        .pattern_num = 1,
        .cfg_mode = BOARD_CODEC_ADC_CFG_MODE_SINGLE_UNIT,
        .cfg = {
            .single_unit = {
                .unit_id = ADC_UNIT_1,
                .atten = ADC_ATTEN_DB_0,
                .bit_width = SOC_ADC_DIGI_MAX_BITWIDTH,
                .channel_id = {2},
            },
        },
    },
    .metadata = NULL,
    .metadata_size = 0,
    .mclk_enabled = false,
    .aec_enabled = false,
    .eq_enabled = false,
    .alc_enabled = false,
};

const static dev_audio_codec_config_t esp_bmgr_audio_dac_cfg = {
    .name = "audio_dac",
    .chip = "internal",
    .type = "audio_codec",
    .data_if_type = 0,
    .adc_enabled = false,
    .adc_max_channel = 0,
    .adc_channel_mask = 0x3,
    .adc_channel_labels = "",
    .adc_init_gain = 0,
    .dac_enabled = true,
    .dac_max_channel = 0,
    .dac_channel_mask = 0x0,
    .dac_init_gain = 0,
    .pa_cfg = {
        .name = "gpio_pa_control",
        .port = 3,
        .active_level = 1,
        .gain = 6.0,
    },
    .i2c_cfg = {
        .name = NULL,
        .port = 0,
        .address = 0,
        .frequency = 0,
    },
    .i2s_cfg = {
        .name = "i2s_audio_out",
        .port = 0,
        .clk_src = 0,
        .tx_aux_out_io = 7,
        .tx_aux_out_line = 0,
        .tx_aux_out_invert = true,
    },
    .adc_cfg = {
        .periph_name = NULL,
        .sample_rate_hz = 0,
        .max_store_buf_size = 0,
        .conv_frame_size = 0,
        .conv_mode = 0,
        .format = 0,
        .pattern_num = 0,
        .cfg_mode = 0,
        .cfg = {
            .single_unit = {
                .unit_id = 0,
                .atten = 0,
                .bit_width = 0,
                .channel_id = {},
            },
        },
    },
    .metadata = NULL,
    .metadata_size = 0,
    .mclk_enabled = false,
    .aec_enabled = false,
    .eq_enabled = false,
    .alc_enabled = false,
};

const static dev_display_lcd_config_t esp_bmgr_display_lcd_cfg = {
    .name = "display_lcd",
    .chip = "ili9341",
    .sub_type = "spi",
    .lcd_width = 160,
    .lcd_height = 80,
    .swap_xy = true,
    .mirror_x = false,
    .mirror_y = true,
    .need_reset = true,
    .invert_color = true,
    .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
    .data_endian = LCD_RGB_DATA_ENDIAN_BIG,
    .bits_per_pixel = 16,
    .sub_cfg = {
        .spi = {
            .spi_name = "spi_display",
            .panel_config = {
                .reset_gpio_num = -1,
                .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
                .data_endian = LCD_RGB_DATA_ENDIAN_BIG,
                .bits_per_pixel = 16,
                .flags = {
                    .reset_active_high = false,
                },
                .vendor_config = "",
            },
            .io_spi_config = {
                .cs_gpio_num = -1,
                .dc_gpio_num = 10,
                .spi_mode = 0,
                .pclk_hz = 40000000,
                .trans_queue_depth = 10,
                .lcd_cmd_bits = 8,
                .lcd_param_bits = 8,
                .cs_ena_pretrans = 0,
                .cs_ena_posttrans = 0,
                .flags = {
                    .dc_high_on_cmd = false,
                    .dc_low_on_data = false,
                    .dc_low_on_param = false,
                    .octal_mode = false,
                    .quad_mode = false,
                    .sio_mode = false,
                    .lsb_first = false,
                    .cs_high_active = false,
                },
            },
        },
    },
};

const static dev_button_config_t esp_bmgr_boot_button_cfg = {
    .sub_type = "gpio",
    .button_timing_cfg = {
        .long_press_time = 2000,
        .short_press_time = 0,
    },
    .events_cfg = {
        .enabled_events = {
            .press_down = 0,
            .press_up = 0,
            .single_click = 1,
            .double_click = 0,
            .multi_click = 0,
            .long_press_start = 0,
            .long_press_hold = 0,
            .long_press_up = 0,
            .press_repeat = 0,
            .press_repeat_done = 0,
            .press_end = 0,
        },
    },
    .sub_cfg = {
        .gpio = {
            .gpio_name = "gpio_boot_button",
            .active_level = 0,
            .enable_power_save = false,
            .disable_pull = false,
        },
    },
    .name = "boot_button",
};

// Device descriptor array
const esp_board_device_desc_t g_esp_board_devices[] = {
    {
        .next = &g_esp_board_devices[1],
        .name = "audio_adc",
        .type = "audio_codec",
        .cfg = &esp_bmgr_audio_adc_cfg,
        .cfg_size = sizeof(esp_bmgr_audio_adc_cfg),
        .init_skip = false,
    },
    {
        .next = &g_esp_board_devices[2],
        .name = "audio_dac",
        .type = "audio_codec",
        .cfg = &esp_bmgr_audio_dac_cfg,
        .cfg_size = sizeof(esp_bmgr_audio_dac_cfg),
        .init_skip = false,
    },
    {
        .next = &g_esp_board_devices[3],
        .name = "display_lcd",
        .type = "display_lcd",
        .cfg = &esp_bmgr_display_lcd_cfg,
        .cfg_size = sizeof(esp_bmgr_display_lcd_cfg),
        .init_skip = false,
    },
    {
        .next = NULL,
        .name = "boot_button",
        .type = "button",
        .cfg = &esp_bmgr_boot_button_cfg,
        .cfg_size = sizeof(esp_bmgr_boot_button_cfg),
        .init_skip = false,
    },
};
