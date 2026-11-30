/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include "lcd_nv3002b.h"

#include <stdlib.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_lcd_nv3022b.h"
#include "esp_lcd_panel_io.h"
#include "esp_log.h"

#include "demo_rgb565.h"

static const nv3022b_lcd_init_cmd_t nv3002b_custom_init_cmds[] = {
    {0xFF, (uint8_t[]){0xA5}, 1, 0},
    {0x41, (uint8_t[]){0x00}, 1, 0},
    {0x53, (uint8_t[]){0x0F}, 1, 0},
    {0x54, (uint8_t[]){0x0F}, 1, 0},
    {0x55, (uint8_t[]){0x5A}, 1, 0},
    {0x56, (uint8_t[]){0x5A}, 1, 0},
    {0xF2, (uint8_t[]){0x46}, 1, 0},
    {0x3A, (uint8_t[]){0x05}, 1, 0},
    {0x80, (uint8_t[]){0x10}, 1, 0},
    {0x57, (uint8_t[]){0x01}, 1, 0},
    {0x8F, (uint8_t[]){0x00, 0x02}, 2, 0},
    {0x35, NULL, 0, 0},
    {0x46, (uint8_t[]){0x11}, 1, 0},
    {0x47, (uint8_t[]){0x12, 0x13}, 2, 0},
    {0x83, (uint8_t[]){0x56}, 1, 0},
    {0x84, (uint8_t[]){0xD0}, 1, 0},
    {0x85, (uint8_t[]){0x48}, 1, 0},
    {0x60, (uint8_t[]){0x00}, 1, 0},
    {0x70, (uint8_t[]){0x00}, 1, 0},
    {0x61, (uint8_t[]){0x06}, 1, 0},
    {0x71, (uint8_t[]){0x06}, 1, 0},
    {0x62, (uint8_t[]){0x09}, 1, 0},
    {0x72, (uint8_t[]){0x0C}, 1, 0},
    {0x63, (uint8_t[]){0x0A}, 1, 0},
    {0x73, (uint8_t[]){0x0C}, 1, 0},
    {0x64, (uint8_t[]){0x0A}, 1, 0},
    {0x74, (uint8_t[]){0x0C}, 1, 0},
    {0x65, (uint8_t[]){0x07}, 1, 0},
    {0x75, (uint8_t[]){0x07}, 1, 0},
    {0x66, (uint8_t[]){0x2E}, 1, 0},
    {0x76, (uint8_t[]){0x33}, 1, 0},
    {0x67, (uint8_t[]){0x33}, 1, 0},
    {0x77, (uint8_t[]){0x44}, 1, 0},
    {0x68, (uint8_t[]){0x42}, 1, 0},
    {0x78, (uint8_t[]){0x47}, 1, 0},
    {0x69, (uint8_t[]){0x07}, 1, 0},
    {0x79, (uint8_t[]){0x09}, 1, 0},
    {0x6A, (uint8_t[]){0x0C}, 1, 0},
    {0x7A, (uint8_t[]){0x18}, 1, 0},
    {0x6B, (uint8_t[]){0x14}, 1, 0},
    {0x7B, (uint8_t[]){0x13}, 1, 0},
    {0x6C, (uint8_t[]){0x29}, 1, 0},
    {0x7C, (uint8_t[]){0x29}, 1, 0},
    {0x6D, (uint8_t[]){0x31}, 1, 0},
    {0x7D, (uint8_t[]){0x31}, 1, 0},
    {0x6E, (uint8_t[]){0x0F}, 1, 0},
    {0x7E, (uint8_t[]){0x0F}, 1, 0},
    {0x6F, (uint8_t[]){0x00}, 1, 0},
    {0xE6, (uint8_t[]){0x22}, 1, 0},
    {0xE9, (uint8_t[]){0x32}, 1, 0},
    {0xEB, (uint8_t[]){0x10}, 1, 0},
    {0xEC, (uint8_t[]){0x01}, 1, 0},
    {0xED, (uint8_t[]){0x12}, 1, 0},
    {0xEE, (uint8_t[]){0x22}, 1, 0},
    {0xEF, (uint8_t[]){0x23}, 1, 0},
    {0xF0, (uint8_t[]){0x10}, 1, 0},
    {0x9B, (uint8_t[]){0x48}, 1, 0},
    {0x9C, (uint8_t[]){0xA0}, 1, 0},
    {0x9D, (uint8_t[]){0x16}, 1, 0},
    {0x9E, (uint8_t[]){0xC5}, 1, 0},
    {0xA0, (uint8_t[]){0x08, 0x00}, 2, 0},
    {0xA1, (uint8_t[]){0x89}, 1, 0},
    {0xA2, (uint8_t[]){0x8A}, 1, 0},
    {0xA3, (uint8_t[]){0x87}, 1, 0},
    {0xA4, (uint8_t[]){0x88}, 1, 0},
    {0xA8, (uint8_t[]){0x03}, 1, 0},
    {0xAA, (uint8_t[]){0xB4}, 1, 0},
    {0xAB, (uint8_t[]){0x02, 0x07}, 2, 0},
    {0xAC, (uint8_t[]){0x00, 0x10}, 2, 0},
    {0xAD, (uint8_t[]){0x02, 0x07}, 2, 0},
    {0xAE, (uint8_t[]){0x00, 0x10}, 2, 0},
    {0xB9, (uint8_t[]){0x82}, 1, 0},
    {0xBA, (uint8_t[]){0x83}, 1, 0},
    {0xBB, (uint8_t[]){0x00}, 1, 0},
    {0xBC, (uint8_t[]){0x81}, 1, 0},
    {0xBD, (uint8_t[]){0x86}, 1, 0},
    {0xBE, (uint8_t[]){0x87}, 1, 0},
    {0xBF, (uint8_t[]){0x84}, 1, 0},
    {0xC0, (uint8_t[]){0x85}, 1, 0},
    {0xC4, (uint8_t[]){0x03}, 1, 0},
    {0xC5, (uint8_t[]){0x00}, 1, 0},
    {0xC6, (uint8_t[]){0xC0}, 1, 0},
    {0xC7, (uint8_t[]){0x01}, 1, 0},
    {0xC8, (uint8_t[]){0xAA}, 1, 0},
    {0xC9, (uint8_t[]){0x01}, 1, 0},
    {0xCA, (uint8_t[]){0x00}, 1, 0},
    {0xCB, (uint8_t[]){0x03}, 1, 0},
    {0xCC, (uint8_t[]){0x02}, 1, 0},
    {0xCD, (uint8_t[]){0x55}, 1, 0},
    {0xCE, (uint8_t[]){0xFD}, 1, 0},
    {0xCF, (uint8_t[]){0xFC}, 1, 0},
    {0xD0, (uint8_t[]){0xFF}, 1, 0},
    {0xD1, (uint8_t[]){0xFE}, 1, 0},
    {0xD2, (uint8_t[]){0x8E}, 1, 0},
    {0xD3, (uint8_t[]){0x02, 0x03}, 2, 0},
    {0xD7, (uint8_t[]){0x03, 0x03}, 2, 0},
    {0xD9, (uint8_t[]){0xB4, 0xB4}, 2, 0},
    {0x11, NULL, 0, 120},
    {0xA0, (uint8_t[]){0x08, 0x00}, 2, 0},
    {0xA1, (uint8_t[]){0x89}, 1, 0},
    {0xA2, (uint8_t[]){0x8A}, 1, 0},
    {0xA3, (uint8_t[]){0x87}, 1, 0},
    {0xA4, (uint8_t[]){0x88}, 1, 0},
    {0xA8, (uint8_t[]){0x03}, 1, 0},
    {0xAA, (uint8_t[]){0xB4}, 1, 0},
    {0xAB, (uint8_t[]){0x02, 0x07}, 2, 0},
    {0xAC, (uint8_t[]){0x00, 0x10}, 2, 0},
    {0xAD, (uint8_t[]){0x02, 0x07}, 2, 0},
    {0xAE, (uint8_t[]){0x00, 0x10}, 2, 0},
    {0xB9, (uint8_t[]){0x82}, 1, 0},
    {0xBA, (uint8_t[]){0x83}, 1, 0},
    {0xBB, (uint8_t[]){0x00}, 1, 0},
    {0xBC, (uint8_t[]){0x81}, 1, 0},
    {0xBD, (uint8_t[]){0x86}, 1, 0},
    {0xBE, (uint8_t[]){0x87}, 1, 0},
    {0xBF, (uint8_t[]){0x84}, 1, 0},
    {0xC0, (uint8_t[]){0x85}, 1, 0},
    {0xC4, (uint8_t[]){0x03}, 1, 0},
    {0xC5, (uint8_t[]){0x00}, 1, 0},
    {0xC6, (uint8_t[]){0xC0}, 1, 0},
    {0xC7, (uint8_t[]){0x01}, 1, 0},
    {0xC8, (uint8_t[]){0xAA}, 1, 0},
    {0xC9, (uint8_t[]){0x01}, 1, 0},
    {0xCA, (uint8_t[]){0x00}, 1, 0},
    {0xCB, (uint8_t[]){0x03}, 1, 0},
    {0xCC, (uint8_t[]){0x02}, 1, 0},
    {0xCD, (uint8_t[]){0x55}, 1, 0},
    {0xCE, (uint8_t[]){0xFD}, 1, 0},
    {0xCF, (uint8_t[]){0xFC}, 1, 0},
    {0xD0, (uint8_t[]){0xFF}, 1, 0},
    {0xD1, (uint8_t[]){0xFE}, 1, 0},
    {0xD2, (uint8_t[]){0x8E}, 1, 0},
    {0xD3, (uint8_t[]){0x02, 0x03}, 2, 0},
    {0xD7, (uint8_t[]){0x03, 0x03}, 2, 0},
    {0xD9, (uint8_t[]){0xB4, 0xB4}, 2, 0},
    {0x36, (uint8_t[]){0x00}, 1, 0},
    {0x29, NULL, 0, 20},
};

static nv3022b_vendor_config_t nv3002b_vendor_cfg = {
    .init_cmds = nv3002b_custom_init_cmds,
    .init_cmds_size = sizeof(nv3002b_custom_init_cmds) / sizeof(nv3022b_lcd_init_cmd_t),
};

static const char *TAG = "lcd_nv3002b";

#define LCD_HOST SPI2_HOST
#define LCD_HRES 240
#define LCD_VRES 240
#define LCD_DRAW_LINES 40
#define LCD_PIXEL_CLOCK_HZ 40000000
#define LCD_PIN_SCLK 1
#define LCD_PIN_MOSI 0
#define LCD_PIN_CS 38
#define LCD_PIN_DC 2
#define LCD_PIN_RST 42
#define LCD_PIN_BL 41
#define LCD_PIN_POWER 40
#define LCD_BL_ACTIVE_HIGH 1
#define LCD_POWER_ACTIVE_HIGH 0

typedef struct {
    esp_lcd_panel_io_handle_t io;
    esp_lcd_panel_handle_t panel;
    SemaphoreHandle_t flush_done;
    bool initialized;
} lcd_nv3002b_ctx_t;

static lcd_nv3002b_ctx_t s_lcd = {0};

#if CONFIG_JOYINSIDE_LCD_NV3002B_ENABLE
static esp_err_t lcd_nv3002b_validate_pins(void)
{
    return ESP_OK;
}

static void lcd_nv3002b_backlight_on(void)
{
    int bl_pin = LCD_PIN_BL;
    if (bl_pin < 0) {
        return;
    }

    const gpio_config_t bl_gpio_config = {
        .pin_bit_mask = 1ULL << bl_pin,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };

    ESP_ERROR_CHECK(gpio_config(&bl_gpio_config));
    int bl_level = LCD_BL_ACTIVE_HIGH ? 1 : 0;
    gpio_set_level(bl_pin, bl_level);
    ESP_LOGI(TAG, "LCD backlight GPIO%d set to %d", bl_pin, bl_level);
}

static void lcd_nv3002b_power_on(void)
{
    int power_pin = LCD_PIN_POWER;
    if (power_pin < 0) {
        return;
    }

    const gpio_config_t power_gpio_config = {
        .pin_bit_mask = 1ULL << power_pin,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };

    ESP_ERROR_CHECK(gpio_config(&power_gpio_config));
    int power_level = 0;
#if LCD_POWER_ACTIVE_HIGH
    power_level = 1;
#endif
    gpio_set_level(power_pin, power_level);
    ESP_LOGI(TAG, "LCD power GPIO%d set to %d", power_pin, power_level);
}

IRAM_ATTR static bool lcd_nv3002b_notify_flush_ready(esp_lcd_panel_io_handle_t panel_io,
                                                     esp_lcd_panel_io_event_data_t *edata,
                                                     void *user_ctx)
{
    (void)panel_io;
    (void)edata;
    BaseType_t need_yield = pdFALSE;
    SemaphoreHandle_t flush_done = (SemaphoreHandle_t)user_ctx;

    xSemaphoreGiveFromISR(flush_done, &need_yield);
    return need_yield == pdTRUE;
}

static esp_err_t lcd_nv3002b_apply_panel_flags(void)
{
    ESP_RETURN_ON_ERROR(esp_lcd_panel_swap_xy(s_lcd.panel, true), TAG, "swap xy failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_mirror(s_lcd.panel, false, true), TAG, "mirror setup failed");
    return ESP_OK;
}

static void lcd_nv3002b_cleanup(void)
{
    if (s_lcd.panel) {
        esp_lcd_panel_del(s_lcd.panel);
        s_lcd.panel = NULL;
    }
    if (s_lcd.io) {
        esp_lcd_panel_io_del(s_lcd.io);
        s_lcd.io = NULL;
    }
    if (s_lcd.flush_done) {
        vSemaphoreDelete(s_lcd.flush_done);
        s_lcd.flush_done = NULL;
    }
    s_lcd.initialized = false;
}
#endif

esp_err_t lcd_nv3002b_init(void)
{
#if !CONFIG_JOYINSIDE_LCD_NV3002B_ENABLE
    return ESP_OK;
#else
    esp_err_t ret = lcd_nv3002b_validate_pins();
    if (ret != ESP_OK) {
        return ret;
    }

    if (s_lcd.initialized) {
        return ESP_OK;
    }

    lcd_nv3002b_power_on();
    vTaskDelay(pdMS_TO_TICKS(20));

    // Turn the backlight on early so "no image" and "no backlight" can be diagnosed separately.
    lcd_nv3002b_backlight_on();

    s_lcd.flush_done = xSemaphoreCreateBinary();
    if (!s_lcd.flush_done) {
        ESP_LOGE(TAG, "create flush semaphore failed");
        return ESP_ERR_NO_MEM;
    }

    const spi_bus_config_t bus_config = NV3022B_PANEL_BUS_SPI_CONFIG(
        LCD_PIN_SCLK,
        LCD_PIN_MOSI,
        LCD_HRES * LCD_DRAW_LINES * sizeof(uint16_t));

    ret = spi_bus_initialize(LCD_HOST, &bus_config, SPI_DMA_CH_AUTO);
    if (ret == ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "SPI host %d already initialized, reusing it", LCD_HOST);
    } else if (ret != ESP_OK) {
        ESP_LOGE(TAG, "spi_bus_initialize failed: %s", esp_err_to_name(ret));
        lcd_nv3002b_cleanup();
        return ret;
    }

    esp_lcd_panel_io_spi_config_t io_config = NV3022B_PANEL_IO_SPI_CONFIG(
        LCD_PIN_CS,
        LCD_PIN_DC,
        lcd_nv3002b_notify_flush_ready,
        s_lcd.flush_done);
    io_config.pclk_hz = LCD_PIXEL_CLOCK_HZ;
    io_config.trans_queue_depth = 1;

    ret = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &io_config, &s_lcd.io);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_lcd_new_panel_io_spi failed: %s", esp_err_to_name(ret));
        lcd_nv3002b_cleanup();
        return ret;
    }

    const esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = LCD_PIN_RST,
#if ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(5, 0, 0)
        .color_space = ESP_LCD_COLOR_SPACE_RGB,
#elif ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(6, 0, 0)
        .rgb_endian = LCD_RGB_ENDIAN_RGB,
#else
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
#endif
        .bits_per_pixel = 16,
        .flags = {
            .reset_active_high = 0,
        },
        .vendor_config = &nv3002b_vendor_cfg,
    };

    ret = esp_lcd_new_panel_nv3022b(s_lcd.io, &panel_config, &s_lcd.panel);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_lcd_new_panel_nv3022b failed: %s", esp_err_to_name(ret));
        lcd_nv3002b_cleanup();
        return ret;
    }

    ESP_GOTO_ON_ERROR(esp_lcd_panel_reset(s_lcd.panel), err, TAG, "panel reset failed");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_init(s_lcd.panel), err, TAG, "panel init failed");
    ESP_GOTO_ON_ERROR(lcd_nv3002b_apply_panel_flags(), err, TAG, "panel flags setup failed");
#if ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(5, 0, 0)
    ESP_GOTO_ON_ERROR(esp_lcd_panel_disp_off(s_lcd.panel, false), err, TAG, "panel enable failed");
#else
    ESP_GOTO_ON_ERROR(esp_lcd_panel_disp_on_off(s_lcd.panel, true), err, TAG, "panel enable failed");
#endif

    lcd_nv3002b_backlight_on();
    s_lcd.initialized = true;

    ESP_LOGI(TAG, "NV3002B initialized on SPI%d, resolution %dx%d",
             LCD_HOST == SPI2_HOST ? 2 : 3,
             LCD_HRES,
             LCD_VRES);

    ESP_RETURN_ON_ERROR(lcd_nv3002b_clear((uint16_t)0x0000), TAG, "clear panel failed");

    return ESP_OK;

err:
    lcd_nv3002b_cleanup();
    return ret;
#endif
}

bool lcd_nv3002b_is_ready(void)
{
#if !CONFIG_JOYINSIDE_LCD_NV3002B_ENABLE
    return false;
#else
    return s_lcd.initialized;
#endif
}

esp_lcd_panel_handle_t lcd_nv3002b_get_panel(void)
{
#if !CONFIG_JOYINSIDE_LCD_NV3002B_ENABLE
    return NULL;
#else
    return s_lcd.panel;
#endif
}

esp_err_t lcd_nv3002b_clear(uint16_t rgb565_color)
{
#if !CONFIG_JOYINSIDE_LCD_NV3002B_ENABLE
    return ESP_ERR_NOT_SUPPORTED;
#else
    if (!s_lcd.initialized || !s_lcd.panel) {
        return ESP_ERR_INVALID_STATE;
    }

    const size_t pixel_count = (size_t)LCD_HRES * LCD_DRAW_LINES;
    uint8_t *color_buf = heap_caps_malloc(pixel_count * sizeof(uint16_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!color_buf) {
        ESP_LOGE(TAG, "alloc clear buffer failed");
        return ESP_ERR_NO_MEM;
    }

    for (size_t i = 0; i < pixel_count; i++) {
        color_buf[i * 2] = (uint8_t)(rgb565_color >> 8);
        color_buf[i * 2 + 1] = (uint8_t)(rgb565_color & 0xFF);
    }

    esp_err_t ret = ESP_OK;
    for (int y = 0; y < LCD_VRES; y += LCD_DRAW_LINES) {
        int draw_lines = LCD_DRAW_LINES;
        if ((y + draw_lines) > LCD_VRES) {
            draw_lines = LCD_VRES - y;
        }

        ret = esp_lcd_panel_draw_bitmap(s_lcd.panel,
                                        0,
                                        y,
                                        LCD_HRES,
                                        y + draw_lines,
                                        color_buf);
        if (ret != ESP_OK) {
            break;
        }

        if (xSemaphoreTake(s_lcd.flush_done, pdMS_TO_TICKS(1000)) != pdTRUE) {
            ret = ESP_ERR_TIMEOUT;
            ESP_LOGE(TAG, "wait flush done timeout");
            break;
        }
    }

    free(color_buf);
    return ret;
#endif
}

typedef enum {
    LCD_DIAG_RGB_MSB = 0,
    LCD_DIAG_RGB_LSB,
    LCD_DIAG_BGR_MSB,
    LCD_DIAG_BGR_LSB,
} lcd_diag_mode_t;

static uint16_t lcd_nv3002b_swap_rb_565(uint16_t color)
{
    uint16_t r = (color >> 11) & 0x1F;
    uint16_t g = (color >> 5) & 0x3F;
    uint16_t b = color & 0x1F;
    return (uint16_t)((b << 11) | (g << 5) | r);
}

static uint16_t lcd_nv3002b_diag_color(int x, int y, int width, int height)
{
    if (x >= width - 12) {
        return 0x07E0;
    }
    if (y >= height - 12) {
        return 0x001F;
    }
    if (x < 12) {
        return 0xFFE0;
    }
    if (x == width / 2 || y == height / 2) {
        return 0xFFFF;
    }
    if (x >= width / 2 - 4 && x <= width / 2 + 4 &&
        y >= height / 2 - 4 && y <= height / 2 + 4) {
        return 0xF81F;
    }
    return 0x0000;
}

static void lcd_nv3002b_diag_write_pixel(uint8_t *dst, uint16_t color, lcd_diag_mode_t mode)
{
    if (mode == LCD_DIAG_BGR_MSB || mode == LCD_DIAG_BGR_LSB) {
        color = lcd_nv3002b_swap_rb_565(color);
    }

    if (mode == LCD_DIAG_RGB_LSB || mode == LCD_DIAG_BGR_LSB) {
        dst[0] = (uint8_t)(color & 0xFF);
        dst[1] = (uint8_t)(color >> 8);
    } else {
        dst[0] = (uint8_t)(color >> 8);
        dst[1] = (uint8_t)(color & 0xFF);
    }
}

esp_err_t lcd_nv3002b_test_pattern(void)
{
#if !CONFIG_JOYINSIDE_LCD_NV3002B_ENABLE
    return ESP_ERR_NOT_SUPPORTED;
#else
    if (!s_lcd.initialized || !s_lcd.panel) {
        return ESP_ERR_INVALID_STATE;
    }

    const int hres = LCD_HRES;
    const int vres = LCD_VRES;
    const size_t pixel_count = (size_t)hres * LCD_DRAW_LINES;
    uint8_t *line_buf = heap_caps_malloc(pixel_count * sizeof(uint16_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!line_buf) {
        ESP_LOGE(TAG, "alloc test pattern buffer failed");
        return ESP_ERR_NO_MEM;
    }

    esp_err_t ret = ESP_OK;

    for (int y = 0; y < vres; y += LCD_DRAW_LINES) {
        int draw_lines = LCD_DRAW_LINES;
        if ((y + draw_lines) > vres) {
            draw_lines = vres - y;
        }

        for (int line = 0; line < draw_lines; line++) {
            int actual_y = y + line;
            for (int x = 0; x < hres; x++) {
                uint16_t color = lcd_nv3002b_diag_color(x, actual_y, hres, vres);
                lcd_nv3002b_diag_write_pixel(&line_buf[((line * hres) + x) * 2], color, LCD_DIAG_RGB_MSB);
            }
        }

        ret = esp_lcd_panel_draw_bitmap(s_lcd.panel, 0, y, hres, y + draw_lines, line_buf);
        if (ret != ESP_OK) {
            break;
        }

        if (xSemaphoreTake(s_lcd.flush_done, pdMS_TO_TICKS(1000)) != pdTRUE) {
            ret = ESP_ERR_TIMEOUT;
            ESP_LOGE(TAG, "wait flush done timeout");
            break;
        }
    }

    free(line_buf);
    return ret;
#endif
}

esp_err_t lcd_nv3002b_show_hello(void)
{
#if !CONFIG_JOYINSIDE_LCD_NV3002B_ENABLE
    return ESP_ERR_NOT_SUPPORTED;
#else
    if (!s_lcd.initialized || !s_lcd.panel) {
        return ESP_ERR_INVALID_STATE;
    }

    const int hres = LCD_HRES;
    const int vres = LCD_VRES;
    if (hres != DEMO_RGB565_WIDTH || vres != DEMO_RGB565_HEIGHT) {
        ESP_LOGE(TAG,
                 "image size mismatch, lcd=%dx%d image=%dx%d",
                 hres,
                 vres,
                 DEMO_RGB565_WIDTH,
                 DEMO_RGB565_HEIGHT);
        return ESP_ERR_INVALID_SIZE;
    }

    esp_err_t ret = esp_lcd_panel_draw_bitmap(s_lcd.panel, 0, 0, hres, vres, g_demo_rgb565);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "draw hello image failed: %s", esp_err_to_name(ret));
        return ret;
    }

    if (xSemaphoreTake(s_lcd.flush_done, pdMS_TO_TICKS(1000)) != pdTRUE) {
        ESP_LOGE(TAG, "wait hello image flush done timeout");
        return ESP_ERR_TIMEOUT;
    }

    return ESP_OK;
#endif
}
