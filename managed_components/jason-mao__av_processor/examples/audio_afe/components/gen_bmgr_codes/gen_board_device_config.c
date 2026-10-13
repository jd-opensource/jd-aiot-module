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
#include "dev_camera.h"
#include "dev_display_lcd.h"
#include "dev_fs_fat.h"
#include "dev_gpio_expander.h"
#include "dev_lcd_touch.h"
#include "driver/sdmmc_host.h"
#include "sdmmc_cmd.h"

// Device configuration structures
const static dev_audio_codec_config_t esp_bmgr_audio_dac_cfg = {
    .name = "audio_dac",
    .chip = "es8311",
    .type = "audio_codec",
    .data_if_type = 0,
    .adc_enabled = false,
    .adc_max_channel = 0,
    .adc_channel_mask = 0x3,
    .adc_channel_labels = "",
    .adc_init_gain = 0,
    .dac_enabled = true,
    .dac_max_channel = 1,
    .dac_channel_mask = 0x1,
    .dac_init_gain = 0,
    .pa_cfg = {
        .name = "gpio_power_amp",
        .port = 48,
        .active_level = 1,
        .gain = 6.0,
    },
    .i2c_cfg = {
        .name = "i2c_master",
        .port = 0,
        .address = 48,
        .frequency = 400000,
    },
    .i2s_cfg = {
        .name = "i2s_audio_out",
        .port = 0,
        .clk_src = 0,
        .tx_aux_out_io = -1,
        .tx_aux_out_line = 0,
        .tx_aux_out_invert = false,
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

const static dev_audio_codec_config_t esp_bmgr_audio_adc_cfg = {
    .name = "audio_adc",
    .chip = "es7210",
    .type = "audio_codec",
    .data_if_type = 0,
    .adc_enabled = true,
    .adc_max_channel = 4,
    .adc_channel_mask = 0x7,
    .adc_channel_labels = "NA,RE,FR,FL",
    .adc_init_gain = 0,
    .dac_enabled = false,
    .dac_max_channel = 0,
    .dac_channel_mask = 0x0,
    .dac_init_gain = 0,
    .pa_cfg = {
        .name = NULL,
        .port = -1,
        .active_level = 0,
        .gain = 0.0,
    },
    .i2c_cfg = {
        .name = "i2c_master",
        .port = 0,
        .address = 128,
        .frequency = 400000,
    },
    .i2s_cfg = {
        .name = "i2s_audio_in",
        .port = 0,
        .clk_src = 0,
        .tx_aux_out_io = -1,
        .tx_aux_out_line = 0,
        .tx_aux_out_invert = false,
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

const static dev_fs_fat_config_t esp_bmgr_fs_sdcard_cfg = {
    .name = "fs_sdcard",
    .mount_point = "/sdcard",
    .frequency = SDMMC_FREQ_HIGHSPEED,
    .vfs_config = {
        .format_if_mount_failed = false,
        .max_files = 5,
        .allocation_unit_size = 16384,
    },
    .sub_type = "sdmmc",
    .sub_cfg = {
        .sdmmc = {
            .slot = SDMMC_HOST_SLOT_1,
            .bus_width = 1,
            .slot_flags = SDMMC_SLOT_FLAG_INTERNAL_PULLUP,
            .pins = {
                .clk = 15,
                .cmd = 7,
                .d0 = 4,
                .d1 = -1,
                .d2 = -1,
                .d3 = -1,
                .d4 = -1,
                .d5 = -1,
                .d6 = -1,
                .d7 = -1,
                .cd = -1,
                .wp = -1,
            },
            .ldo_chan_id = -1,
        },
    },
};

const static dev_io_expander_config_t esp_bmgr_gpio_expander_cfg = {
    .name = "gpio_expander",
    .type = "gpio_expander",
    .chip = "tca9554",
    .i2c_name = "i2c_master",
    .i2c_addr_count = 2,
    .i2c_addr = {112, 64},
    .max_pins = 8,
    .output_io_mask = 14,
    .output_io_level_mask = 14,
    .enable_mode_set = false,
    .output_io_mode_mask = 0,
    .io_pullup_mask = 0,
    .io_pulldown_mask = 0,
    .input_io_mask = 0,
};

const static dev_display_lcd_config_t esp_bmgr_display_lcd_cfg = {
    .name = "display_lcd",
    .chip = "ili9341",
    .sub_type = "spi",
    .lcd_width = 320,
    .lcd_height = 240,
    .swap_xy = false,
    .mirror_x = true,
    .mirror_y = true,
    .need_reset = false,
    .invert_color = false,
    .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR,
    .data_endian = LCD_RGB_DATA_ENDIAN_BIG,
    .bits_per_pixel = 16,
    .sub_cfg = {
        .spi = {
            .spi_name = "spi_display",
            .panel_config = {
                .reset_gpio_num = -1,
                .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR,
                .data_endian = LCD_RGB_DATA_ENDIAN_BIG,
                .bits_per_pixel = 16,
                .flags = {
                    .reset_active_high = false,
                },
                .vendor_config = NULL,
            },
            .io_spi_config = {
                .cs_gpio_num = -1,
                .dc_gpio_num = 2,
                .spi_mode = 0,
                .pclk_hz = 60000000,
                .trans_queue_depth = 1,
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
                    .psram_dma_direct = false,
                },
            },
        },
    },
};

const static dev_lcd_touch_config_t esp_bmgr_lcd_touch_cfg = {
    .name = "lcd_touch",
    .chip = "auto",
    .type = "lcd_touch",
    .sub_type = "i2c",
    .touch_config = {
        .x_max = 320,
        .y_max = 240,
        .rst_gpio_num = -1,
        .int_gpio_num = -1,
        .levels = {
            .reset = 0,
            .interrupt = 0,
        },
        .flags = {
            .swap_xy = false,
            .mirror_x = false,
            .mirror_y = false,
        },
        .process_coordinates = NULL,
        .interrupt_callback = NULL,
        .user_data = NULL,
        .driver_data = NULL,
    },
    .sub_cfg = {
        .i2c = {
            .i2c_name = "i2c_master",
            .i2c_addr_count = 2,
            .i2c_addr = {0x48, 0x28, 0x00, 0x00},
            .io_i2c_config = {
                .dev_addr = 0,
                .control_phase_bytes = 1,
                .dc_bit_offset = 0,
                .lcd_cmd_bits = 16,
                .lcd_param_bits = 0,
                .scl_speed_hz = 100000,
                .flags = {
                    .dc_low_on_data = false,
                    .disable_control_phase = true,
                },
                .transaction_timeout_ms = 0,
            },
        },
    },
};

const static dev_camera_config_t esp_bmgr_camera_cfg = {
    .name = "camera",
    .type = "camera",
    .sub_type = "dvp",
    .sub_cfg = {
        .dvp = {
            .i2c_name = "i2c_master",
            .i2c_freq = 100000,
            .reset_io = -1,
            .pwdn_io = -1,
            .dvp_io = {
                .data_width = CAM_CTLR_DATA_WIDTH_8,
                .data_io = {13, 47, 14, 3, 12, 42, 41, 39, -1, -1, -1, -1, -1, -1, -1, -1},
                .vsync_io = 21,
                .de_io = 38,
                .pclk_io = 11,
                .xclk_io = 40,
            },
            .xclk_freq = 10000000,
        },
    },
};

const static dev_button_config_t esp_bmgr_adc_button_group_cfg = {
    .sub_type = "adc_multi",
    .button_timing_cfg = {
        .long_press_time = 2000,
        .short_press_time = 100,
    },
    .events_cfg = {
        .enabled_events = {
            .press_down = 1,
            .press_up = 1,
            .single_click = 1,
            .double_click = 1,
            .multi_click = 0,
            .long_press_start = 1,
            .long_press_hold = 0,
            .long_press_up = 1,
            .press_repeat = 0,
            .press_repeat_done = 0,
            .press_end = 0,
        },
    },
    .sub_cfg = {
        .adc = {
            .adc_name = "adc_oneshot",
            .multi = {
                .button_num = 6,
                .voltage_range = {380, 820, 1110, 1650, 1980, 2410},
                .button_labels = {"VOLUME_UP", "VOLUME_DOWN", "SET", "PLAY", "MUTE", "REC"},
                .max_voltage = 3000,
            },
        },
    },
    .name = "adc_button_group",
};

// Device descriptor array
static const char* esp_bmgr_display_lcd_deps[] = {
    "gpio_expander",
};

const esp_board_device_desc_t g_esp_board_devices[] = {
    {
        .next = &g_esp_board_devices[1],
        .name = "audio_dac",
        .chip = "es8311",
        .type = "audio_codec",
        .sub_type = NULL,
        .cfg = &esp_bmgr_audio_dac_cfg,
        .cfg_size = sizeof(esp_bmgr_audio_dac_cfg),
        .init_skip = false,
        .depends_on = NULL,
        .depends_on_num = 0,
    },
    {
        .next = &g_esp_board_devices[2],
        .name = "audio_adc",
        .chip = "es7210",
        .type = "audio_codec",
        .sub_type = NULL,
        .cfg = &esp_bmgr_audio_adc_cfg,
        .cfg_size = sizeof(esp_bmgr_audio_adc_cfg),
        .init_skip = false,
        .depends_on = NULL,
        .depends_on_num = 0,
    },
    {
        .next = &g_esp_board_devices[3],
        .name = "fs_sdcard",
        .chip = NULL,
        .type = "fs_fat",
        .sub_type = "sdmmc",
        .cfg = &esp_bmgr_fs_sdcard_cfg,
        .cfg_size = sizeof(esp_bmgr_fs_sdcard_cfg),
        .init_skip = false,
        .depends_on = NULL,
        .depends_on_num = 0,
    },
    {
        .next = &g_esp_board_devices[4],
        .name = "gpio_expander",
        .chip = "tca9554",
        .type = "gpio_expander",
        .sub_type = NULL,
        .cfg = &esp_bmgr_gpio_expander_cfg,
        .cfg_size = sizeof(esp_bmgr_gpio_expander_cfg),
        .init_skip = false,
        .depends_on = NULL,
        .depends_on_num = 0,
    },
    {
        .next = &g_esp_board_devices[5],
        .name = "display_lcd",
        .chip = "ili9341",
        .type = "display_lcd",
        .sub_type = "spi",
        .cfg = &esp_bmgr_display_lcd_cfg,
        .cfg_size = sizeof(esp_bmgr_display_lcd_cfg),
        .init_skip = false,
        .depends_on = esp_bmgr_display_lcd_deps,
        .depends_on_num = 1,
    },
    {
        .next = &g_esp_board_devices[6],
        .name = "lcd_touch",
        .chip = "auto",
        .type = "lcd_touch",
        .sub_type = "i2c",
        .cfg = &esp_bmgr_lcd_touch_cfg,
        .cfg_size = sizeof(esp_bmgr_lcd_touch_cfg),
        .init_skip = false,
        .depends_on = NULL,
        .depends_on_num = 0,
    },
    {
        .next = &g_esp_board_devices[7],
        .name = "camera",
        .chip = NULL,
        .type = "camera",
        .sub_type = "dvp",
        .cfg = &esp_bmgr_camera_cfg,
        .cfg_size = sizeof(esp_bmgr_camera_cfg),
        .init_skip = false,
        .depends_on = NULL,
        .depends_on_num = 0,
    },
    {
        .next = NULL,
        .name = "adc_button_group",
        .chip = NULL,
        .type = "button",
        .sub_type = "adc_multi",
        .cfg = &esp_bmgr_adc_button_group_cfg,
        .cfg_size = sizeof(esp_bmgr_adc_button_group_cfg),
        .init_skip = false,
        .depends_on = NULL,
        .depends_on_num = 0,
    },
};
