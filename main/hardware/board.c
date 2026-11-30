/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

//#include "config.h"
#include <esp_log.h>
#include <driver/i2c_master.h>
#include <driver/i2s_std.h>
#include <driver/i2s_tdm.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <assert.h>
#include <driver/gpio.h>
#include <esp_codec_dev.h>
#include <esp_codec_dev_defaults.h>

#include <math.h>

#define BOARD_TYPE "JD-AIoT-S3"

#include "joyinside_log.h"
#include "joyinside_err.h"

#include "board.h"

// Audio Sample Rate Configuration
#define AUDIO_INPUT_SAMPLE_RATE  16000
#define AUDIO_OUTPUT_SAMPLE_RATE 16000

// I2S DMA Configuration
#define AUDIO_CODEC_DMA_DESC_NUM  4
#define AUDIO_CODEC_DMA_FRAME_NUM 480

#define AUDIO_I2S_GPIO_MCLK GPIO_NUM_16
#define AUDIO_I2S_GPIO_WS   GPIO_NUM_45
#define AUDIO_I2S_GPIO_BCLK GPIO_NUM_9
#define AUDIO_I2S_GPIO_DIN  GPIO_NUM_10
#define AUDIO_I2S_GPIO_DOUT GPIO_NUM_8

#define AUDIO_CODEC_PA_PIN       GPIO_NUM_48
#define AUDIO_CODEC_I2C_SDA_PIN  GPIO_NUM_17
#define AUDIO_CODEC_I2C_SCL_PIN  GPIO_NUM_18
#define AUDIO_CODEC_ES8311_ADDR  ES8311_CODEC_DEFAULT_ADDR
#define AUDIO_CODEC_ES7210_ADDR  ES7210_CODEC_DEFAULT_ADDR

#define BOARD_INPUT_DEFAULT_GAIN 34.0

typedef struct board {
    i2c_master_bus_handle_t i2c_bus;

    // Audio codec interfaces
    const audio_codec_data_if_t* data_if;
    const audio_codec_ctrl_if_t* out_ctrl_if;
    const audio_codec_ctrl_if_t* in_ctrl_if;
    const audio_codec_if_t* out_codec_if;
    const audio_codec_if_t* in_codec_if;
    const audio_codec_gpio_if_t* gpio_if;

    // I2S handles
    i2s_chan_handle_t tx_handle;
    i2s_chan_handle_t rx_handle;

    // Codec devices
    esp_codec_dev_handle_t output_dev;
    esp_codec_dev_handle_t input_dev;

    // Thread safety
    //pthread_mutex_t data_if_mutex;

    // State
    bool input_enabled;
    bool output_enabled ;
    int input_sample_rate;
    int output_sample_rate;
    int output_volume ;
    float input_gain;

}board_t;

static board_t *_g_board =NULL;

board_t *get_board_instance() {
    return _g_board;
}

void *board_get_output_dev()
{
    return (_g_board?(void *)_g_board->output_dev:NULL);
}

void *board_get_input_dev()
{
    return (_g_board?(void *)_g_board->input_dev:NULL);
}

static esp_codec_dev_vol_map_t default_volume_maps[] = {
#ifdef CONFIG_VENDOR_MEILING
    { .vol = 100, .db_value = -05.90},
    { .vol = 90,  .db_value = -06.45},
    { .vol = 80,  .db_value = -07.07},
    { .vol = 70,  .db_value = -07.77},
    { .vol = 60,  .db_value = -08.57}, 
    { .vol = 50,  .db_value = -09.53}, 
    { .vol = 50,  .db_value = -10.70},
    { .vol = 30,  .db_value = -12.20},
    { .vol = 20,  .db_value = -14.32},
    { .vol = 10,  .db_value = -17.95},
    { .vol = 1,   .db_value = -30.00} 
#elifdef CONFIG_VENDOR_TONGSHIJIE
    { .vol = 1,   .db_value = -30.00f}, 
    { .vol = 10,  .db_value = -16.94 },
    { .vol = 20,  .db_value = -13.01 },
    { .vol = 30,  .db_value = -10.61 },
    { .vol = 40,  .db_value = -9.08  },
    { .vol = 50,  .db_value = -7.81  },
    { .vol = 60,  .db_value = -6.78  },
    { .vol = 70,  .db_value = -5.90  },
    { .vol = 80,  .db_value = -5.14  }, 
    { .vol = 90,  .db_value = -4.60  },
    { .vol = 100, .db_value = -3.00  } 
#elifdef CONFIG_VENDOR_XIANGSHAN
    { .vol = 1,   .db_value = -30.00f}, 
    { .vol = 10,  .db_value = -20.94 },
    { .vol = 20,  .db_value = -17.01 },
    { .vol = 30,  .db_value = -15.61 },
    { .vol = 40,  .db_value = -12.08 },
    { .vol = 50,  .db_value = -10.81 },
    { .vol = 60,  .db_value = -9.78  },
    { .vol = 70,  .db_value = -8.90  },
    { .vol = 80,  .db_value = -7.14  }, 
    { .vol = 90,  .db_value = -6.60  },
    { .vol = 100, .db_value = -5.00  } 
#elifdef CONFIG_VENDOR_AILISHITE
    { .vol = 1,   .db_value = -30.00f}, 
    { .vol = 10,  .db_value = -20.94 },
    { .vol = 20,  .db_value = -17.01 },
    { .vol = 30,  .db_value = -15.61 },
    { .vol = 40,  .db_value = -13.08 },
    { .vol = 50,  .db_value = -12.81 },
    { .vol = 60,  .db_value = -11.78 },
    { .vol = 70,  .db_value = -10.90 },
    { .vol = 80,  .db_value = -9.14  }, 
    { .vol = 90,  .db_value = -8.60  },
    { .vol = 100, .db_value = -7.00  } 
#elifdef CONFIG_VENDOR_HUIDA_TOILET
    { .vol = 1,   .db_value = -15.00f}, 
    { .vol = 10,  .db_value = -10.94 },
    { .vol = 20,  .db_value = -7.01 },
    { .vol = 30,  .db_value = -5.61 },
    { .vol = 40,  .db_value = -3.08 },
    { .vol = 50,  .db_value = -1.81 },
    { .vol = 60,  .db_value = -0.78  },
    { .vol = 70,  .db_value = 0.90  },
    { .vol = 80,  .db_value = 1.14  }, 
    { .vol = 90,  .db_value = 1.60  },
    { .vol = 100, .db_value = 2.00  } 
#elifdef CONFIG_VENDOR_ZHIHUASHI
    { .vol = 1,   .db_value = -30.00f}, 
    { .vol = 10,  .db_value = -28.94 },
    { .vol = 20,  .db_value = -27.01 },
    { .vol = 30,  .db_value = -25.61 },
    { .vol = 40,  .db_value = -23.08 },
    { .vol = 50,  .db_value = -21.81 },
    { .vol = 60,  .db_value = -20.78 },
    { .vol = 70,  .db_value = -19.90 },
    { .vol = 80,  .db_value = -18.14 }, 
    { .vol = 90,  .db_value = -17.60 },
    { .vol = 100, .db_value = -16.00 }
#elifdef CONFIG_VENDOR_HUIDA_SHOWERHEAD
    { .vol = 1,   .db_value = -30.00f}, 
    { .vol = 10,  .db_value = -16.94 },
    { .vol = 20,  .db_value = -13.01 },
    { .vol = 30,  .db_value = -10.61 },
    { .vol = 40,  .db_value = -9.08  },
    { .vol = 50,  .db_value = -8.00  },
    { .vol = 60,  .db_value = -7.00  },
    { .vol = 70,  .db_value = -6.50  },
    { .vol = 80,  .db_value = -6.14  }, 
    { .vol = 90,  .db_value = -5.68  },
    { .vol = 100, .db_value = -5.00  } 
#elifdef CONFIG_VENDOR_LEISHI_FLOORLAMP
    { .vol = 1,   .db_value = -30.00f}, 
    { .vol = 10,  .db_value = -16.94 },
    { .vol = 20,  .db_value = -13.01 },
    { .vol = 30,  .db_value = -10.61 },
    { .vol = 40,  .db_value = -8.08  },
    { .vol = 50,  .db_value = -5.00  },
    { .vol = 60,  .db_value = -6.00  },
    { .vol = 70,  .db_value = -6.50  },
    { .vol = 80,  .db_value = -7.14  }, 
    { .vol = 90,  .db_value = -8.68  },
    { .vol = 100, .db_value = -9.00  }
#else
    { .vol = 1,   .db_value = -30.00f}, 
    { .vol = 10,  .db_value = -16.94 },
    { .vol = 20,  .db_value = -13.01 },
    { .vol = 30,  .db_value = -10.61 },
    { .vol = 40,  .db_value = -9.08  },
    { .vol = 50,  .db_value = -7.81  },
    { .vol = 60,  .db_value = -6.78  },
    { .vol = 70,  .db_value = -5.90  },
    { .vol = 80,  .db_value = -5.14  }, 
    { .vol = 90,  .db_value = -4.48  },
    { .vol = 100, .db_value = -3.88  } 
#endif
};

#define VOL_MAX             100     /* 音量最大档位：0 ~ 100 */
#define VOL_CURVE_K         3.0     /* 曲线强度，越大低音量越细腻 */

static double calc_db_log_fine_low(int vol, double minDb, double maxDb, double k)
{
    double t;
    double f;
    double db;

    if (vol <= 1) {
        return minDb;
    }

    if (vol >= VOL_MAX) {
        return maxDb;
    }

    /*
     * 归一化：
     * vol = 1       -> t = 0
     * vol = VOL_MAX -> t = 1
     */
    t = (double)(vol - 1) / (double)(VOL_MAX - 1);

    /*
     * LOG_FINE_LOW 曲线：
     *
     * f(t) = 1 - log(1 + k * (1 - t)) / log(1 + k)
     *
     * 特点：
     * - t 接近 0，也就是低音量区域时，f 增长较慢；
     * - t 接近 1，也就是高音量区域时，f 增长较快；
     * - 适合低音量区域精细调节。
     */
    //f = 1.0 - log1p(k * (1.0 - t)) / log1p(k);
    f = log1p(k * t) / log1p(k);

    db = minDb + f * (maxDb - minDb);

    return db;
}

joyinside_err_t board_init() 
{
    if (_g_board) 
        return JOYINSIDE_OK;

    _g_board = malloc(sizeof(board_t));
    if (!_g_board) {
        return JOYINSIDE_ERR_NO_MEM;
    }
    esp_err_t ret = ESP_OK;
    memset(_g_board, 0x00, sizeof(board_t));

    _g_board->input_enabled = false;
    _g_board->output_enabled = false;
    _g_board->output_volume = 90;
    _g_board->input_gain = BOARD_INPUT_DEFAULT_GAIN;

    joyinside_log_info("Initializing board");
    i2c_master_bus_config_t i2c_bus_cfg ={
        .i2c_port = (i2c_port_t)1,
        .sda_io_num = AUDIO_CODEC_I2C_SDA_PIN,
        .scl_io_num = AUDIO_CODEC_I2C_SCL_PIN,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .intr_priority = 0,
        .trans_queue_depth = 0,
        .flags ={
            .enable_internal_pullup = 1,
        },
    };

    ret =i2c_new_master_bus(&i2c_bus_cfg, &_g_board->i2c_bus);
    if ( ret != ESP_OK) {
        joyinside_log_err("i2c_new_master_bus error: %d", ret);
        return JOYINSIDE_ERR_FAIL;
    }

    _g_board->input_sample_rate = AUDIO_INPUT_SAMPLE_RATE;
    _g_board->output_sample_rate = AUDIO_OUTPUT_SAMPLE_RATE;

    i2s_chan_config_t chan_cfg ={
        .id = I2S_NUM_0,
        .role =I2S_ROLE_MASTER,
        .dma_desc_num = AUDIO_CODEC_DMA_DESC_NUM,
        .dma_frame_num = AUDIO_CODEC_DMA_FRAME_NUM,
        .auto_clear_after_cb = true,
        .auto_clear_before_cb = true,
        .intr_priority = 0,
    };

    ret = i2s_new_channel(&chan_cfg, &_g_board->tx_handle, &_g_board->rx_handle);
    if (ret != ESP_OK) {
        joyinside_log_err("i2s_new_channel error: %d", ret);
        return JOYINSIDE_ERR_FAIL;
    }

    // TX (output) uses standard mode
    i2s_std_config_t std_cfg ={
        .clk_cfg ={
            .sample_rate_hz =(uint32_t)_g_board->output_sample_rate,
            .clk_src = I2S_CLK_SRC_DEFAULT,
            .ext_clk_freq_hz = 0,
            .mclk_multiple = I2S_MCLK_MULTIPLE_256
        },
        .slot_cfg ={
            .data_bit_width = I2S_DATA_BIT_WIDTH_16BIT,
            .slot_bit_width = I2S_SLOT_BIT_WIDTH_AUTO,
            .slot_mode = I2S_SLOT_MODE_STEREO,
            .slot_mask = I2S_STD_SLOT_BOTH,
            .ws_width = I2S_DATA_BIT_WIDTH_16BIT,
            .ws_pol = false,
            .bit_shift = true,
            .left_align = true,
            .big_endian = false,
            .bit_order_lsb = false
        },
        .gpio_cfg ={
            .mclk = AUDIO_I2S_GPIO_MCLK,
            .bclk = AUDIO_I2S_GPIO_BCLK,
            .ws = AUDIO_I2S_GPIO_WS,
            .dout = AUDIO_I2S_GPIO_DOUT,
            .din = I2S_GPIO_UNUSED,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false
            }
        }
    };

    // RX (input) uses TDM mode for ES7210 (4-channel ADC)
    i2s_tdm_slot_mask_t slot_mask = I2S_TDM_SLOT0 | I2S_TDM_SLOT1 | I2S_TDM_SLOT2 | I2S_TDM_SLOT3;
    //i2s_tdm_slot_mask_t slot_mask = I2S_TDM_SLOT0 | I2S_TDM_SLOT3;
    i2s_tdm_config_t tdm_cfg ={
        .clk_cfg ={
            .sample_rate_hz = (uint32_t)_g_board->input_sample_rate,
            .clk_src =I2S_CLK_SRC_DEFAULT,
            .ext_clk_freq_hz = 0,
            .mclk_multiple = I2S_MCLK_MULTIPLE_256,
            .bclk_div = 8,
        },
        .slot_cfg ={
            .data_bit_width = I2S_DATA_BIT_WIDTH_16BIT,
            .slot_bit_width = I2S_SLOT_BIT_WIDTH_AUTO,
            .slot_mode = I2S_SLOT_MODE_STEREO,
            .slot_mask = slot_mask,
            .ws_width = I2S_TDM_AUTO_WS_WIDTH,
            .ws_pol = false,
            .bit_shift = true,
            .left_align = false,
            .big_endian = false,
            .bit_order_lsb = false,
            .skip_mask = false,
            .total_slot =I2S_TDM_AUTO_SLOT_NUM
        },
        .gpio_cfg ={
            .mclk = AUDIO_I2S_GPIO_MCLK,
            .bclk = AUDIO_I2S_GPIO_BCLK,
            .ws = AUDIO_I2S_GPIO_WS,
            .dout = I2S_GPIO_UNUSED,
            .din = AUDIO_I2S_GPIO_DIN,
            .invert_flags ={
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false
            }
        }
    };

    ret = i2s_channel_init_std_mode(_g_board->tx_handle, &std_cfg);
    if (ret != ESP_OK) {
        joyinside_log_err("i2s_channel_init_std_mode error: %d", ret);
        return JOYINSIDE_ERR_FAIL;
    }
    ret = i2s_channel_init_tdm_mode(_g_board->rx_handle, &tdm_cfg);
    if (ret != ESP_OK) {
        joyinside_log_err("i2s_channel_init_tdm_mode error: %d", ret);
        return JOYINSIDE_ERR_FAIL;
    }
    joyinside_log_info("Duplex channels created (TX: STD, RX: TDM)");

    // Initialize I2S data interface
    audio_codec_i2s_cfg_t i2s_cfg ={
        .port = I2S_NUM_0,
        .rx_handle =_g_board->rx_handle,
        .tx_handle =_g_board->tx_handle,
    };
    _g_board->data_if = audio_codec_new_i2s_data(&i2s_cfg);
    if (!_g_board->data_if) {
        joyinside_log_err("audio_codec_new_i2s_data return nullptr.");
        return JOYINSIDE_ERR_FAIL;
    }

    // Initialize ES8311 (Output DAC)
    audio_codec_i2c_cfg_t i2c_cfg ={
        .port =(i2c_port_t)1,
        .addr = AUDIO_CODEC_ES8311_ADDR,
        .bus_handle = _g_board->i2c_bus,
    };
    _g_board->out_ctrl_if = audio_codec_new_i2c_ctrl(&i2c_cfg);
    if (!_g_board->out_ctrl_if) {
        joyinside_log_err("audio_codec_new_i2c_ctrl return nullptr.");
        return JOYINSIDE_ERR_FAIL;
    }

    _g_board->gpio_if = audio_codec_new_gpio();
    if (!_g_board->gpio_if) {
        joyinside_log_err("audio_codec_new_i2c_ctrl return nullptr.");
        return JOYINSIDE_ERR_FAIL;
    }
    
    es8311_codec_cfg_t es8311_cfg ={
        .ctrl_if = _g_board->out_ctrl_if,
        .gpio_if = _g_board->gpio_if,
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC,
        .pa_pin = AUDIO_CODEC_PA_PIN,
        .use_mclk = true,
        .hw_gain.pa_voltage = 5.0,
        .hw_gain.codec_dac_voltage = 3.3,
        .hw_gain.pa_gain = 0.0,
    };
    _g_board->out_codec_if = es8311_codec_new(&es8311_cfg);
    if (!_g_board->out_codec_if) {
        joyinside_log_err("es8311_codec_new return nullptr.");
        return JOYINSIDE_ERR_FAIL;
    }

    esp_codec_dev_cfg_t dev_cfg ={
        .dev_type =ESP_CODEC_DEV_TYPE_OUT,
        .codec_if =_g_board->out_codec_if,
        .data_if =_g_board->data_if,
    };
    _g_board->output_dev = esp_codec_dev_new(&dev_cfg);
    if (!_g_board->output_dev) {
        joyinside_log_err("esp_codec_dev_new return nullptr.");
        return JOYINSIDE_ERR_FAIL;
    }

    // Initialize ES7210 (Input ADC) - always needed for audio input
    i2c_cfg.addr = AUDIO_CODEC_ES7210_ADDR;
    _g_board->in_ctrl_if = audio_codec_new_i2c_ctrl(&i2c_cfg);
    if (!_g_board->in_ctrl_if ) {
        joyinside_log_err("audio_codec_new_i2c_ctrl es7210 return nullptr.");
        return JOYINSIDE_ERR_FAIL;
    }

    es7210_codec_cfg_t es7210_cfg ={};
    es7210_cfg.ctrl_if = _g_board->in_ctrl_if;
    es7210_cfg.mic_selected = ES7210_SEL_MIC1 | ES7210_SEL_MIC2 | ES7210_SEL_MIC3 | ES7210_SEL_MIC4;
    _g_board->in_codec_if = es7210_codec_new(&es7210_cfg);
    assert(_g_board->in_codec_if != NULL);

    dev_cfg.dev_type = ESP_CODEC_DEV_TYPE_IN;
    dev_cfg.codec_if =_g_board->in_codec_if;
    _g_board->input_dev = esp_codec_dev_new(&dev_cfg);
    assert(_g_board->input_dev != NULL);

    esp_codec_dev_vol_curve_t vol_curve = {
        .count = sizeof(default_volume_maps)/sizeof(esp_codec_dev_vol_map_t),
        .vol_map = default_volume_maps,
    };

    int i = 0;
    for ( i = 0; i < vol_curve.count; i ++) {
        joyinside_log_debug("vol = %d, db = %.2f", default_volume_maps[i].vol, default_volume_maps[i].db_value);
    }

    // 设置自定义音量曲线
    ret = esp_codec_dev_set_vol_curve(_g_board->output_dev, &vol_curve);
    if (ret != ESP_OK) {
        // 处理错误，例如打印日志
        ESP_LOGE("AUDIO", "Failed to set volume curve");
    }

    ESP_ERROR_CHECK(i2s_channel_enable(_g_board->rx_handle));
    ESP_ERROR_CHECK(i2s_channel_enable(_g_board->tx_handle));

    board_enable_output(true);

    #if 1
    esp_codec_dev_set_out_vol(_g_board->output_dev, 0);
    char *buf = malloc(960);
    memset(buf, 0xff, 960);
    //int i = 0;
    for (i = 0; i < 50; i++) {   //20ms * 50
        esp_codec_dev_write(_g_board->output_dev, buf, 960);
    }
    free(buf);
    #endif
    joyinside_log_info("Audio codec initialized success.");
    
    return JOYINSIDE_OK;
}

void board_finish() {
    if (!_g_board) {
        return;
    }

    if (_g_board->input_dev) {
        esp_codec_dev_close(_g_board->input_dev);
        esp_codec_dev_delete(_g_board->input_dev);
    }
    if (_g_board->output_dev) {
        esp_codec_dev_close(_g_board->output_dev);
        esp_codec_dev_delete(_g_board->output_dev);
    }
    if (_g_board->in_codec_if) {
        audio_codec_delete_codec_if(_g_board->in_codec_if);
    }
    if (_g_board->out_codec_if) {
        audio_codec_delete_codec_if(_g_board->out_codec_if);
    }
    if (_g_board->in_ctrl_if) {
        audio_codec_delete_ctrl_if(_g_board->in_ctrl_if);
    }
    if (_g_board->out_ctrl_if) {
        audio_codec_delete_ctrl_if(_g_board->out_ctrl_if);
    }
    if (_g_board->gpio_if) {
        audio_codec_delete_gpio_if(_g_board->gpio_if);
    }
    if (_g_board->data_if) {
        audio_codec_delete_data_if(_g_board->data_if);
    }
    if (_g_board->tx_handle) {
        i2s_channel_disable(_g_board->tx_handle);
        i2s_del_channel(_g_board->tx_handle);
    }
    if (_g_board->rx_handle) {
        i2s_channel_disable(_g_board->rx_handle);
        i2s_del_channel(_g_board->rx_handle);
    }
    memset(_g_board, 0x00, sizeof(board_t));
    free(_g_board);
    _g_board =NULL;
    return;
}


int board_start() {
    if (!_g_board) {
        return JOYINSIDE_ERR_NOT_INIT;
    }
    ESP_ERROR_CHECK(i2s_channel_enable(_g_board->rx_handle));
    ESP_ERROR_CHECK(i2s_channel_enable(_g_board->tx_handle));
    joyinside_log_info("I2S channels enabled");

    //board_enable_input(true);
    //board_enable_output(false);
    //short buf[1024] = {0x00};
    //board_output_data(buf, sizeof(buf));

    return JOYINSIDE_OK;
}

void board_set_output_volume(int volume) {
    _g_board->output_volume = volume;
    if (_g_board->output_dev) {
        esp_codec_dev_set_out_vol(_g_board->output_dev, volume);
    }
}

void board_get_output_volume(int *volume) {

    if (!volume) {
        return;
    }
    *volume = _g_board->output_volume;
    return;
    /*
    if (_g_board->output_dev) {
        esp_codec_dev_get_out_vol(_g_board->output_dev, volume);
    } else {
        *volume = _g_board->output_volume;
    }
    */
}

void board_enable_input(bool enable) {

    if (!_g_board || !_g_board->input_dev) {
        joyinside_log_warn("baord not init or init failed.");
        return;
    }
    //TODO add the task mutex lock
    if (enable == _g_board->input_enabled) {
        //TODO add the task mutex unlock
        return;
    }
    if (enable) {
        esp_codec_dev_sample_info_t fs ={
            .bits_per_sample = 16,
            .channel = 4,
            .channel_mask = ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0) | ESP_CODEC_DEV_MAKE_CHANNEL_MASK(1) | ESP_CODEC_DEV_MAKE_CHANNEL_MASK(2) | ESP_CODEC_DEV_MAKE_CHANNEL_MASK(3),
            .sample_rate = (uint32_t)_g_board->output_sample_rate,
            .mclk_multiple = 0,
        };
        ESP_ERROR_CHECK(esp_codec_dev_open(_g_board->input_dev, &fs));
        ESP_ERROR_CHECK(esp_codec_dev_set_in_gain(_g_board->input_dev, _g_board->input_gain));
        joyinside_log_info("Input enabled: channels=%d, channel_mask=0x%x, sample_rate=%lu, gain=%.1f",
                 fs.channel, fs.channel_mask, fs.sample_rate, _g_board->input_gain);
    } else {
        ESP_ERROR_CHECK(esp_codec_dev_close(_g_board->input_dev));
        joyinside_log_info("Input disabled");
    }
    _g_board->input_enabled = enable;
    //TODO: add the task mutex unlock
    return;
}

void board_enable_output(bool enable) 
{
    //joyinside_log_info("board_enable_output is %s", enable?"true":"false");
    if (!_g_board || !_g_board->output_dev) {
        joyinside_log_warn("baord not init or init failed.");
        return;
    }

    //TODO: add the task mutex lock
    if (enable == _g_board->output_enabled) {
        //TODO: add the task mutex unlock
        //joyinside_log_debug(">>>>>Thi oputput enable is some(%s), do not change.", enable?"true":"false");
        return;
    }
    joyinside_log_info("board_enable_output is %s", enable?"true":"false");
    if (enable) {
        esp_codec_dev_sample_info_t fs ={
            .bits_per_sample =16,
            .channel = 1,
            .channel_mask = 0,
            .sample_rate =(uint32_t)_g_board->output_sample_rate,
            .mclk_multiple = 0,
        };
        ESP_ERROR_CHECK(esp_codec_dev_open(_g_board->output_dev, &fs));
        ESP_ERROR_CHECK(esp_codec_dev_set_out_vol(_g_board->output_dev, _g_board->output_volume));
        joyinside_log_info("Output enabled: sample_rate=%lu, volume=%d", fs.sample_rate, _g_board->output_volume);
    } else {
        ESP_ERROR_CHECK(esp_codec_dev_set_out_vol(_g_board->output_dev, 0));
        ESP_ERROR_CHECK(esp_codec_dev_close(_g_board->output_dev));
        joyinside_log_info("Output disabled");
    }
    _g_board->output_enabled = enable;
}

bool board_output_is_enable()
{
    return _g_board?_g_board->output_enabled:false;
}

bool board_input_is_enable()
{
    return _g_board?_g_board->input_enabled:false;
}

bool board_is_enable()
{
    if (_g_board->input_enabled && _g_board->output_enabled) {
        return true;
    }
    return false;
}

void board_enable(bool enable) {
    board_enable_output(enable);
    board_enable_input(enable);
}

int board_output_data(int16_t *data, int size) {
    if (_g_board && _g_board->output_enabled && _g_board->output_dev ) {
        return esp_codec_dev_write(_g_board->output_dev, data, size);
    }
    return 0;
}

int board_input_data(int16_t *data, int size) {
    if (_g_board && _g_board->input_enabled && _g_board->input_dev) {
        return esp_codec_dev_read(_g_board->input_dev, data, size);
    } else {
        return -1;
    }
}

#if 0
void board_output_data_by_speed(int16_t *data, int size, float speed) //0.5 //2倍速， 1.25 //0.75倍速， 1.5 //0.5倍速
{    
    if (speed >= 0.99 && speed <= 1.01) {
        board_output_data(data, size);
        return;
    }

    int out_sample_rate =(int)(_g_board->output_sample_rate * speed);
#define PERCHANNEL_SAMPLE 512
    aea_rate_cvt_cfg_t cvt_cfg ={
        .src_rate =_g_board->output_sample_rate,   // 输入采样率
        .src_ch =1,                                // 输入声道数（假设双声道）
        .src_bits =AEA_BITS_PER_SAMPLE_16,         // 位宽 16bit
        .dest_rate =out_sample_rate,               // 输出采样率（0.5倍速时）
        .dest_ch =1,                               // 输出声道数（保持不变）
        .dest_bits =AEA_BITS_PER_SAMPLE_16,
        .type =AEA_RATE_CONVERT_TYPE_INTERPOLATE,  // 插值类型
        .perchannel_in_samples =PERCHANNEL_SAMPLE,               // 每通道每次处理的输入样本数（根据需求调整）
    };
    aea_rate_cvt_handle_t cvt_handle =aea_rate_cvt_open(&cvt_cfg);
    if (!cvt_handle) {
        joyinside_log_err("aea_rate_cvt_open failed, use default speed(1.0)");
        board_output_data(data, size);
        return;
    }

    int max_output_samples =aea_rate_cvt_get_max_out_samples(cvt_handle, size / 2 / 2);    // 根据输入样本数估算
    int16_t *output_buf =malloc(max_output_samples * 2 * sizeof(int16_t));                 // 双声道 16bit
    if (!output_buf) {
        joyinside_log_err("OOM at alloc outpubuf in speed output pcm data.");
        aea_rate_cvt_close(cvt_handle);
        board_output_data(data, size);
        return;
    }

    int in_len =size; // 输入数据总字节数
    int in_offset =0;
    int out_samples_per_ch =0;
    while (in_offset < in_len) {
        int in_samples_avail =(in_len - in_offset) / (1 * sizeof(int16_t));    // 剩余样本数（每样本 2 字节 * 2 声道）

        int in_samples_this =in_samples_avail < PERCHANNEL_SAMPLE ? in_samples_avail:PERCHANNEL_SAMPLE;        // 每通道处理样本数，需符合配置

        // 调用重采样处理
        aea_rate_cvt_process(cvt_handle, 
                            (int16_t *)((uint8_t *)data + in_offset),  // 输入数据指针
                            in_samples_this,                     // 每通道输入样本数
                            output_buf,                          // 输出缓冲区
                            &out_samples_per_ch);                // 实际输出的每通道样本数

        // 将输出数据写入 codec 播放
        int out_bytes =out_samples_per_ch * 1 * sizeof(int16_t); // 总字节数
        board_output_data(output_buf, out_bytes);
        in_offset += in_samples_this * 1 * sizeof(int16_t); // 更新输入偏移
    }

    aea_rate_cvt_close(cvt_handle);
    free(output_buf);
    return;
}
#endif

void board_input_set_gain(float gain)
{
    if (!_g_board || !_g_board->input_dev || _g_board->input_gain == gain) {
        return;
    }
    _g_board->input_gain = gain;
    esp_codec_dev_set_in_gain(_g_board->input_dev, _g_board->input_gain);
    return;
}

int board_input_get_gain()
{
    return _g_board?_g_board->input_gain:BOARD_INPUT_DEFAULT_GAIN;
}

int board_output_set_volume_map(volume_map_params_t *params)
{
    if (!params || !_g_board || !_g_board->output_dev) {
        joyinside_log_warn("The board not init.");
        return -1;
    }

    if (params->type > VOLUME_MAP_TYPE_CUSTOM || params->type < VOLUME_MAP_TYPE_DEFAULT) {
        joyinside_log_err("The volume map type invalid: %d.", params->type);
        return -1;
    }

    int i = 0;
    esp_codec_dev_vol_map_t volume_maps[11] = {0x00};
    volume_maps[0].vol = 1;
    for (i = 1; i <= 10; i++) {
        volume_maps[i].vol = i * 10;
    }

    if (params->type == VOLUME_MAP_TYPE_CUSTOM) {
        for (i = 0; i <= 10; i++) {
            volume_maps[i].db_value = params->custome_db_value[i] / 100.0;
        }
    } else if (params->type == VOLUME_MAP_TYPE_LOGARITHMIC_FUNCTION) {
        for ( i = 0; i <= 10; i ++) {
            volume_maps[i].db_value = calc_db_log_fine_low(volume_maps[i].vol, 
                params->logarithmic.min / 100.0, params->logarithmic.max / 100.0, params->logarithmic.k / 100.0);
        }
    }

    esp_codec_dev_vol_curve_t vol_curve = {
        .count = sizeof(volume_maps)/sizeof(esp_codec_dev_vol_map_t),
        .vol_map = volume_maps,
    };

    joyinside_log_info("volume map:\n");
    for ( i = 0; i < vol_curve.count; i ++) {
        joyinside_log_info("vol %d, db %.2f", volume_maps[i].vol, volume_maps[i].db_value);
    }

    int ret = esp_codec_dev_set_vol_curve(_g_board->output_dev, &vol_curve);
    if (ret != ESP_OK) {
        // 处理错误，例如打印日志
        ESP_LOGE("AUDIO", "Failed to set volume curve");
        return -1;
    }

    return 0;
}