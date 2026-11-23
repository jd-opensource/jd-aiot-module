/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include "iot_button.h"
#include "button_gpio.h"

#include "joyinside_log.h"
#include "joyinside_event.h"

#include "state.h"

// 定义按键 GPIO 编号
#define BOARD_BUTTON_GPIO    14 
#define LONG_PRESS_THRESHOLD 5000 // 长按阈值，单位：毫秒
#define BUTTON_ACTIVE_LEVEL 0


static void button_single_click_cb(void *arg, void *data)
{
    joyinside_log_info("single click.");
}

static void button_long_press_5s_cb(void *arg, void *data)
{
    joyinside_log_info("long press 5s.");
    joyinside_set_event(JOYINSIDE_EVENT_RESET);
}

void botton_init(void)
{
    const button_config_t btn_cfg = {0};
    const button_gpio_config_t btn_gpio_cfg = {
        .gpio_num = BOARD_BUTTON_GPIO,
        .active_level = BUTTON_ACTIVE_LEVEL,
    };

    button_handle_t btn = NULL;
    esp_err_t ret = iot_button_new_gpio_device(&btn_cfg, &btn_gpio_cfg, &btn);
    if (ret != ESP_OK) {
        joyinside_log_err("iot_button_new_gpio_device error: %d", ret);
        return;
    }

    // 3. 配置长按触发时间为 5000ms
    iot_button_set_param(btn, BUTTON_LONG_PRESS_TIME_MS, (void *)LONG_PRESS_THRESHOLD);

    // 4. 注册短按（单击）回调
    iot_button_register_cb(btn, BUTTON_SINGLE_CLICK, NULL, button_single_click_cb, NULL);

    // 5. 注册长按开始回调
    iot_button_register_cb(btn, BUTTON_LONG_PRESS_START, NULL, button_long_press_5s_cb, NULL);

    joyinside_log_info("按键功能初始化完成，等待操作...");
}
