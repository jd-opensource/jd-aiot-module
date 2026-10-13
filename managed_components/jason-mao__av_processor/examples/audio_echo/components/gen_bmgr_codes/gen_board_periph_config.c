/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * Auto-generated peripheral configuration file
 * DO NOT MODIFY THIS FILE MANUALLY
 *
 * See LICENSE file for details.
 */

#include <stdlib.h>
#include "esp_board_periph.h"
#include "driver/i2c_master.h"
#include "driver/i2c_types.h"
#include "hal/gpio_types.h"
#include "periph_adc.h"
#include "periph_gpio.h"
#include "periph_i2s.h"
#include "periph_spi.h"

// Peripheral configuration structures
const static i2c_master_bus_config_t esp_bmgr_i2c_master_cfg = {
    .i2c_port = I2C_NUM_0,
    .sda_io_num = 17,
    .scl_io_num = 18,
    .clk_source = I2C_CLK_SRC_DEFAULT,
    .glitch_ignore_cnt = 7,
    .intr_priority = 1,
    .trans_queue_depth = 0,
    .flags = {
            .enable_internal_pullup = true,
        },
};

const static periph_i2s_config_t esp_bmgr_i2s_audio_out_cfg = {
    .port = I2S_NUM_0,
    .role = I2S_ROLE_MASTER,
    .mode = I2S_COMM_MODE_TDM,
    .direction = I2S_DIR_TX,
    .i2s_cfg = {
            .tdm = {
                        .clk_cfg = {
                                        .sample_rate_hz = 48000,
                                        .clk_src = I2S_CLK_SRC_DEFAULT,
                                        .ext_clk_freq_hz = 0,
                                        .mclk_multiple = I2S_MCLK_MULTIPLE_256,
                                        .bclk_div = 8,
                                    },
                        .slot_cfg = {
                                        .data_bit_width = I2S_DATA_BIT_WIDTH_16BIT,
                                        .slot_bit_width = I2S_SLOT_BIT_WIDTH_AUTO,
                                        .slot_mode = I2S_SLOT_MODE_MONO,
                                        .slot_mask = I2S_TDM_SLOT0,
                                        .ws_width = 16,
                                        .ws_pol = false,
                                        .bit_shift = true,
                                        .left_align = false,
                                        .big_endian = false,
                                        .bit_order_lsb = false,
                                        .skip_mask = false,
                                        .total_slot = 2,
                                    },
                        .gpio_cfg = {
                                        .mclk = 16,
                                        .bclk = 9,
                                        .ws = 45,
                                        .dout = 8,
                                        .din = 10,
                                        .invert_flags = {
                                                            .mclk_inv = false,
                                                            .bclk_inv = false,
                                                            .ws_inv = false,
                                                        },
                                    },
                    },
        },
};

const static periph_i2s_config_t esp_bmgr_i2s_audio_in_cfg = {
    .port = I2S_NUM_0,
    .role = I2S_ROLE_MASTER,
    .mode = I2S_COMM_MODE_TDM,
    .direction = I2S_DIR_RX,
    .i2s_cfg = {
            .tdm = {
                        .clk_cfg = {
                                        .sample_rate_hz = 48000,
                                        .clk_src = I2S_CLK_SRC_DEFAULT,
                                        .ext_clk_freq_hz = 0,
                                        .mclk_multiple = I2S_MCLK_MULTIPLE_384,
                                        .bclk_div = 8,
                                    },
                        .slot_cfg = {
                                        .data_bit_width = I2S_DATA_BIT_WIDTH_16BIT,
                                        .slot_bit_width = I2S_SLOT_BIT_WIDTH_AUTO,
                                        .slot_mode = I2S_SLOT_MODE_STEREO,
                                        .slot_mask = I2S_TDM_SLOT0 | I2S_TDM_SLOT1 | I2S_TDM_SLOT2,
                                        .ws_width = 16,
                                        .ws_pol = false,
                                        .bit_shift = true,
                                        .left_align = false,
                                        .big_endian = false,
                                        .bit_order_lsb = false,
                                        .skip_mask = false,
                                        .total_slot = 2,
                                    },
                        .gpio_cfg = {
                                        .mclk = 16,
                                        .bclk = 9,
                                        .ws = 45,
                                        .dout = 8,
                                        .din = 10,
                                        .invert_flags = {
                                                            .mclk_inv = false,
                                                            .bclk_inv = false,
                                                            .ws_inv = false,
                                                        },
                                    },
                    },
        },
};

const static periph_gpio_config_t esp_bmgr_gpio_power_amp_cfg = {
    .gpio_config = {
            .pin_bit_mask = BIT64(48),
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        },
    .default_level = 1,
};

static periph_spi_config_t esp_bmgr_spi_display_cfg = {
    .spi_port = SPI2_HOST,
    .spi_bus_config = {
            .mosi_io_num = 0,
            .miso_io_num = -1,
            .sclk_io_num = 1,
            .quadwp_io_num = -1,
            .quadhd_io_num = -1,
            .data4_io_num = -1,
            .data5_io_num = -1,
            .data6_io_num = -1,
            .data7_io_num = -1,
            .data_io_default_level = false,
            .max_transfer_sz = 6400,
            .flags = 0,
            .isr_cpu_id = ESP_INTR_CPU_AFFINITY_AUTO,
            .intr_flags = 0,
        },
};

const static periph_adc_config_t esp_bmgr_adc_oneshot_cfg = {
    .role = ESP_BOARD_PERIPH_ROLE_ONESHOT,
    .cfg = {
            .oneshot = {
                        .channel_id = 4,
                        .unit_cfg = {
                                        .unit_id = ADC_UNIT_1,
                                        .clk_src = ADC_RTC_CLK_SRC_DEFAULT,
                                        .ulp_mode = ADC_ULP_MODE_DISABLE,
                                    },
                        .chan_cfg = {
                                        .atten = ADC_ATTEN_DB_12,
                                        .bitwidth = ADC_BITWIDTH_12,
                                    },
                    },
        },
};

// Peripheral descriptor array
const esp_board_periph_desc_t g_esp_board_peripherals[] = {
    {
        .next = &g_esp_board_peripherals[1],
        .name = "i2c_master",
        .type = "i2c",
        .format = NULL,
        .role = ESP_BOARD_PERIPH_ROLE_MASTER,
        .cfg = &esp_bmgr_i2c_master_cfg,
        .cfg_size = sizeof(esp_bmgr_i2c_master_cfg),
        .id = 0,
    },
    {
        .next = &g_esp_board_peripherals[2],
        .name = "i2s_audio_out",
        .type = "i2s",
        .format = "tdm-out",
        .role = ESP_BOARD_PERIPH_ROLE_MASTER,
        .cfg = &esp_bmgr_i2s_audio_out_cfg,
        .cfg_size = sizeof(esp_bmgr_i2s_audio_out_cfg),
        .id = 0,
    },
    {
        .next = &g_esp_board_peripherals[3],
        .name = "i2s_audio_in",
        .type = "i2s",
        .format = "tdm-in",
        .role = ESP_BOARD_PERIPH_ROLE_MASTER,
        .cfg = &esp_bmgr_i2s_audio_in_cfg,
        .cfg_size = sizeof(esp_bmgr_i2s_audio_in_cfg),
        .id = 0,
    },
    {
        .next = &g_esp_board_peripherals[4],
        .name = "gpio_power_amp",
        .type = "gpio",
        .format = NULL,
        .role = ESP_BOARD_PERIPH_ROLE_IO,
        .cfg = &esp_bmgr_gpio_power_amp_cfg,
        .cfg_size = sizeof(esp_bmgr_gpio_power_amp_cfg),
        .id = 0,
    },
    {
        .next = &g_esp_board_peripherals[5],
        .name = "spi_display",
        .type = "spi",
        .format = NULL,
        .role = ESP_BOARD_PERIPH_ROLE_MASTER,
        .cfg = &esp_bmgr_spi_display_cfg,
        .cfg_size = sizeof(esp_bmgr_spi_display_cfg),
        .id = 0,
    },
    {
        .next = NULL,
        .name = "adc_oneshot",
        .type = "adc",
        .format = NULL,
        .role = ESP_BOARD_PERIPH_ROLE_ONESHOT,
        .cfg = &esp_bmgr_adc_oneshot_cfg,
        .cfg_size = sizeof(esp_bmgr_adc_oneshot_cfg),
        .id = 0,
    },
};
