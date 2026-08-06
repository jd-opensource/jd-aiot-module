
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
#define AUDIO_CODEC_DMA_DESC_NUM  10
#define AUDIO_CODEC_DMA_FRAME_NUM 240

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

static esp_codec_dev_vol_map_t volume_maps[] = {
#if 0
#ifdef CONFIG_VENDOR_MEILING
    { .vol = 1,   .db_value = -30.00f},
    { .vol = 10,  .db_value = -17.95 },
    { .vol = 20,  .db_value = -14.32 },
    { .vol = 30,  .db_value = -12.20 },
    { .vol = 40,  .db_value = -10.70 }, //box max to -10.5db
    { .vol = 50,  .db_value = -9.53  },
    { .vol = 60,  .db_value = -8.57  },
    { .vol = 70,  .db_value = -7.77  },
    { .vol = 80,  .db_value = -7.07  },
    { .vol = 90,  .db_value = -6.45  },
    { .vol = 100, .db_value = -5.90  }
#elif defined CONFIG_VENDOR_DEMO
    { .vol = 1,   .db_value = -33.00f},
    { .vol = 10,  .db_value = -30 },
    { .vol = 20,  .db_value = -27 },
    { .vol = 30,  .db_value = -24 },
    { .vol = 40,  .db_value = -18.0 },
    { .vol = 50,  .db_value = -15  },
    { .vol = 60,  .db_value = -12  },
    { .vol = 70,  .db_value = -9  },
    { .vol = 80,  .db_value = -6  },
    { .vol = 90,  .db_value = -3  },
    { .vol = 100, .db_value = -0  }
#if 0
    { .vol = 1,   .db_value = -30.00f},
	{ .vol = 10,  .db_value = -20.25f },  
    { .vol = 20,  .db_value = -17.32f },  
    { .vol = 30,  .db_value = -15.59f },  
    { .vol = 40,  .db_value = -14.38f },  
    { .vol = 50,  .db_value = -13.43f },  
    { .vol = 60,  .db_value = -12.66f },  
    { .vol = 70,  .db_value = -12.01f },  
    { .vol = 80,  .db_value = -11.44f },  
    { .vol = 90,  .db_value = -10.94f },  
    { .vol = 100, .db_value = -10.50f }
#endif
#else
#endif
#endif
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
};

#ifdef CONFIG_USE_CUSTOM_VOLUME_MAP
static float __get_vol_db(char *vol_db)
{
    float value = 00.00;
    if (!vol_db) {
        return value;
    }
    char *endptr;
    value = strtof(vol_db, &endptr);
    return value;
}
static void _calc_cust_volume_map()
{
    volume_maps[0].db_value = __get_vol_db(CONFIG_CUSTOM_VOLUME_1);
    volume_maps[1].db_value = __get_vol_db(CONFIG_CUSTOM_VOLUME_10);
    volume_maps[2].db_value = __get_vol_db(CONFIG_CUSTOM_VOLUME_20);
    volume_maps[3].db_value = __get_vol_db(CONFIG_CUSTOM_VOLUME_30);
    volume_maps[4].db_value = __get_vol_db(CONFIG_CUSTOM_VOLUME_40);
    volume_maps[5].db_value = __get_vol_db(CONFIG_CUSTOM_VOLUME_50);
    volume_maps[6].db_value = __get_vol_db(CONFIG_CUSTOM_VOLUME_60);
    volume_maps[7].db_value = __get_vol_db(CONFIG_CUSTOM_VOLUME_70);
    volume_maps[8].db_value = __get_vol_db(CONFIG_CUSTOM_VOLUME_80);
    volume_maps[9].db_value = __get_vol_db(CONFIG_CUSTOM_VOLUME_90);
    volume_maps[10].db_value = __get_vol_db(CONFIG_CUSTOM_VOLUME_100);
}
#endif

#ifdef CONFIG_USE_LOGARITHMIC_FUCTION_MODEL
static float __get_vol_db(char *vol_db)
{
    float value = 00.00;
    if (!vol_db) {
        return value;
    }
    char *endptr;
    value = strtof(vol_db, &endptr);
    return value;
}
#define VOL_MAX             100     /* 音量最大档位：0 ~ 100 */
#define VOL_CURVE_K         3.0     /* 曲线强度，越大低音量越细腻 */
static double calc_db_log_fine_low(int vol, double minDb, double maxDb)
{
    double t;
    double f;
    double db;

    double k = __get_vol_db(CONFIG_USE_LOGARITHMIC_FUCTION_MODEL_CURVE_K);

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
    f = 1.0 - log1p(VOL_CURVE_K * (1.0 - t)) / log1p(VOL_CURVE_K);

    db = minDb + f * (maxDb - minDb);

    return db;
}

static void _calc_logarithmic_fuction_model_vol_map()
{
    int i = 0;
    float max = __get_vol_db(CONFIG_USE_LOGARITHMIC_FUCTION_MODEL_VOL_MAX);
    float min = __get_vol_db(CONFIG_USE_LOGARITHMIC_FUCTION_MODEL_VOL_MIN);

    for ( i = 0; i <= 10; i ++) {
        volume_maps[i].db_value = calc_db_log_fine_low(volume_maps[i].vol, min, max);
    }
}
#endif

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
    _g_board->input_gain = 29.5f;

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
        .auto_clear_before_cb = false,
        .intr_priority =0,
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

#ifdef CONFIG_USE_CUSTOM_VOLUME_MAP 
    _calc_cust_volume_map();
#endif

#ifdef CONFIG_USE_LOGARITHMIC_FUCTION_MODEL
    _calc_logarithmic_fuction_model_vol_map();
#endif

    esp_codec_dev_vol_curve_t vol_curve = {
        .count = sizeof(volume_maps)/sizeof(esp_codec_dev_vol_map_t),
        .vol_map = volume_maps,
    };

    int i = 0;
    for ( i = 0; i < vol_curve.count; i ++) {
        joyinside_log_debug("vol = %d, db = %.2f", volume_maps[i].vol, volume_maps[i].db_value);
    }

    // 设置自定义音量曲线
    ret = esp_codec_dev_set_vol_curve(_g_board->output_dev, &vol_curve);
    if (ret != ESP_OK) {
        // 处理错误，例如打印日志
        ESP_LOGE("AUDIO", "Failed to set volume curve");
    }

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

    board_enable_input(true);
    board_enable_output(true);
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
    if (_g_board->output_dev) {
        esp_codec_dev_get_out_vol(_g_board->output_dev, volume);
    } else {
        *volume = _g_board->output_volume;
    }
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

void board_enable_output(bool enable) {

    if (!_g_board || !_g_board->output_dev) {
        joyinside_log_warn("baord not init or init failed.");
        return;
    }

    //TODO: add the task mutex lock
    if (enable == _g_board->output_enabled) {
        //TODO: add the task mutex unlock
        joyinside_log_debug(">>>>>Thi oputput enable is some(%s), do not change.", enable?"true":"false");
        return;
    }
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
        ESP_ERROR_CHECK(esp_codec_dev_close(_g_board->output_dev));
        joyinside_log_info("Output disabled");
    }
    _g_board->output_enabled = enable;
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
