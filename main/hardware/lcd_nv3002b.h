/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#ifndef JOYINSIDE_LCD_NV3002B_H
#define JOYINSIDE_LCD_NV3002B_H

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_lcd_panel_ops.h"

esp_err_t lcd_nv3002b_init(void);
bool lcd_nv3002b_is_ready(void);
esp_lcd_panel_handle_t lcd_nv3002b_get_panel(void);
esp_err_t lcd_nv3002b_clear(uint16_t rgb565_color);
esp_err_t lcd_nv3002b_test_pattern(void);
esp_err_t lcd_nv3002b_show_hello(void);

#endif
