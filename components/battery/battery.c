/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include <string.h>

#include <esp_adc/adc_oneshot.h>
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"

#include "joyinside_err.h"
#include "joyinside_log.h"

#include "esp_err.h"

#include "battery.h"

struct battery {
    adc_oneshot_unit_handle_t adc_handle;
    adc_cali_handle_t cali_handle;
};

static struct battery *__global_batttery = NULL;

void battery_finish()
{
    if (!__global_batttery) {
        return;
    }
    if (__global_batttery->cali_handle) {
        adc_cali_delete_scheme_curve_fitting(__global_batttery->cali_handle);
    }
    if (__global_batttery->adc_handle) {
        adc_oneshot_del_unit(__global_batttery->adc_handle);
    }
    free(__global_batttery); 
    __global_batttery = NULL;
    return;
}

int battery_init()
{
    if (__global_batttery) {
        return JOYINSIDE_OK;
    }
    joyinside_err_t ret = 0;
    __global_batttery = (struct battery *)malloc(sizeof(struct battery));
    if (!__global_batttery) {
        joyinside_log_err("OOM at alloc global battery info");
        ret = JOYINSIDE_ERR_NO_MEM;
        goto battery_init_err;
    }

    adc_oneshot_unit_init_cfg_t init_config = {
        .unit_id = ADC_UNIT_1,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };

    ret = adc_oneshot_new_unit(&init_config, &__global_batttery->adc_handle);
    if (ret != ESP_OK) {
        joyinside_log_err("adc_oneshot_new_unit err: %s", esp_err_to_name(ret));
        goto battery_init_err;
    }

    //adc_channel_t adc_ch = {0x00};    // ADC通道
    adc_oneshot_chan_cfg_t chan_cfg = {
        .bitwidth = ADC_BITWIDTH_DEFAULT,
        .atten = ADC_ATTEN_DB_12,
    };
    ret = adc_oneshot_config_channel(__global_batttery->adc_handle, ADC_CHANNEL_5, &chan_cfg);
    if (ret != ESP_OK) {
        joyinside_log_err("adc_oneshot_config_channel err: %s", esp_err_to_name(ret));
        goto battery_init_err;
    }
        
    adc_cali_curve_fitting_config_t cali_config = {
        .unit_id = ADC_UNIT_1,
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    
    ret = adc_cali_create_scheme_curve_fitting(&cali_config, &__global_batttery->cali_handle);
     if (ret != ESP_OK) {
        joyinside_log_err("adc_cali_create_scheme_curve_fitting err: %s", esp_err_to_name(ret));
        goto battery_init_err;
    }

    joyinside_log_info("battery init success.\n");

    return JOYINSIDE_OK;

battery_init_err:

    battery_finish();

    return ret;
}

float battery_calc() //unit V
{

#define ERR_VOLTAGE 0.000f
    if (!__global_batttery || 
        !__global_batttery->adc_handle ||
        !__global_batttery->cali_handle ) {
        return ERR_VOLTAGE;
    }
    esp_err_t ret = ESP_OK;
    int raw = 0;
    ret = adc_oneshot_read(__global_batttery->adc_handle, ADC_CHANNEL_5, &raw);
    if (ret != ESP_OK) {
        joyinside_log_err("adc_oneshot_read err: %s", esp_err_to_name(ret));
        return ERR_VOLTAGE;
    }

        
    int mv = 0;
    ret = adc_cali_raw_to_voltage(__global_batttery->cali_handle, raw, &mv);
    if (ret != ESP_OK) {
        joyinside_log_err("adc_oneshot_read err: %s", esp_err_to_name(ret));
        return ERR_VOLTAGE;
    }
    
    float R1 = 301.0f;
    float R2 = 100.0f;    
    float voltage = (float)mv/1000.f * (R1+R2)/R2;
    
    printf("raw: %d, mv: %d, battey %f\n", raw, mv, voltage);


    #if 0
    // 充电时电压变化阈值
    #define CHARGE_DETECT_DELTA 0.4f
    
    // 电池最小也最大工作值
    #define V_MIN 3.5
    #define V_MAX 4.2
    // 计算电量百分比
    float percentage = ((voltage - V_MIN) / (V_MAX - V_MIN)) * 100.0f;
    percentage = percentage < 0 ? 0 : (percentage > 100 ? 100 : percentage);
    bool charging_state = false;
    static float last_voltage = 0.000f;
    
    // 通过电压跳变检测充电状态
    if (voltage > last_voltage + CHARGE_DETECT_DELTA) {
        if (!charging_state) {
            charging_state = true;
        }
    } 
    // 检测电压稳定或下降，判断是否停止充电
    if (voltage <= last_voltage - CHARGE_DETECT_DELTA && charging_state) {
        charging_state = false;
        if (handle->event_cb) {
            handle->event_cb(BAT_EVENT_CHARGING_STOP, voltage, handle->user_data);
        }
    }

    // 触发电压报告事件
    
    // 检查低电量事件
    if (percentage <= handle->config.low_thresh) {

    }
        
    // 检查充满事件
    if (voltage >= handle->config.v_max + CHARGE_DETECT_DELTA*1.75f && charging_state) {
    }
    last_voltage = volatile;
    #endif

    return voltage;
}


#if 0
//R1（301K）+R2（100K）/R2（100K）
    //R1 接正线电阻，R2接地电压
    // mv / adc bitwidth * ((R1+R2)/R2) * (V_REF_ratio)
    // adc读值 / adc 位宽 * 分压比 * 参考电压
    // 参考电压由万用表量出来的参考电压
    // IO6为ADC1_CHANNEL5, 所以上面的参数中需要选ADC_UNIT_1和ADC_CHANNEL_5
    float voltage = (float) mv/4096.f * 4.01f * 4.166f;


#endif

