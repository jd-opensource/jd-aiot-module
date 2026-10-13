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
#include "periph_gpio.h"
#include "periph_i2s.h"
#include "periph_spi.h"

// Peripheral configuration structures
const static periph_i2s_config_t esp_bmgr_i2s_audio_out_cfg = {
    .port = I2S_NUM_0,
    .role = I2S_ROLE_MASTER,
    .mode = I2S_COMM_MODE_PDM,
    .direction = I2S_DIR_TX,
    .i2s_cfg = {
        .pdm_tx = {
            .clk_cfg = {
                .sample_rate_hz = 24000,
                .clk_src = I2S_CLK_SRC_DEFAULT,
                .mclk_multiple = I2S_MCLK_MULTIPLE_256,
                .up_sample_fp = 960,
                .up_sample_fs = 441,
                .bclk_div = 8,
            },
            .slot_cfg = {
                .data_bit_width = I2S_DATA_BIT_WIDTH_16BIT,
                .slot_bit_width = I2S_SLOT_BIT_WIDTH_AUTO,
                .slot_mode = I2S_SLOT_MODE_MONO,
                .sd_prescale = 0,
                .sd_scale = I2S_PDM_SIG_SCALING_MUL_4,
                .hp_scale = I2S_PDM_SIG_SCALING_MUL_4,
                .lp_scale = I2S_PDM_SIG_SCALING_MUL_4,
                .sinc_scale = I2S_PDM_SIG_SCALING_MUL_4,
                .data_fmt = I2S_PDM_DATA_FMT_PCM,
                .line_mode = I2S_PDM_TX_ONE_LINE_CODEC,
                .hp_en = false,
                .hp_cut_off_freq_hz = 35.5,
                .sd_dither = 0,
                .sd_dither2 = 1,
            },
            .gpio_cfg = {
                .clk = -1,
                .dout = 6,
                .invert_flags = {
                    .clk_inv = false,
                },
                .dout2 = -1,
            },
        },
    },
};

const static periph_gpio_config_t esp_bmgr_gpio_pa_control_cfg = {
    .gpio_config = {
        .pin_bit_mask = BIT64(3),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    },
    .default_level = 0,
};

static periph_spi_config_t esp_bmgr_spi_display_cfg = {
    .spi_port = SPI2_HOST,
    .spi_bus_config = {
        .mosi_io_num = 4,
        .miso_io_num = -1,
        .sclk_io_num = 5,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .data4_io_num = -1,
        .data5_io_num = -1,
        .data6_io_num = -1,
        .data7_io_num = -1,
        .data_io_default_level = false,
        .max_transfer_sz = 3200,
        .flags = 0,
        .isr_cpu_id = ESP_INTR_CPU_AFFINITY_AUTO,
        .intr_flags = 0,
    },
};

const static periph_gpio_config_t esp_bmgr_gpio_boot_button_cfg = {
    .gpio_config = {
        .pin_bit_mask = BIT64(9),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    },
    .default_level = 0,
};

// Peripheral descriptor array
const esp_board_periph_desc_t g_esp_board_peripherals[] = {
    {
        .next = &g_esp_board_peripherals[1],
        .name = "i2s_audio_out",
        .type = "i2s",
        .format = "pdm-out",
        .role = ESP_BOARD_PERIPH_ROLE_MASTER,
        .cfg = &esp_bmgr_i2s_audio_out_cfg,
        .cfg_size = sizeof(esp_bmgr_i2s_audio_out_cfg),
        .id = 0,
    },
    {
        .next = &g_esp_board_peripherals[2],
        .name = "gpio_pa_control",
        .type = "gpio",
        .format = NULL,
        .role = ESP_BOARD_PERIPH_ROLE_IO,
        .cfg = &esp_bmgr_gpio_pa_control_cfg,
        .cfg_size = sizeof(esp_bmgr_gpio_pa_control_cfg),
        .id = 0,
    },
    {
        .next = &g_esp_board_peripherals[3],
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
        .name = "gpio_boot_button",
        .type = "gpio",
        .format = NULL,
        .role = ESP_BOARD_PERIPH_ROLE_IO,
        .cfg = &esp_bmgr_gpio_boot_button_cfg,
        .cfg_size = sizeof(esp_bmgr_gpio_boot_button_cfg),
        .id = 0,
    },
};
