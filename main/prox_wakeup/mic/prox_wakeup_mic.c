/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include <math.h>
#include <stdbool.h>
#include <string.h>
#include "joyinside_err.h"
#include "joyinside_log.h"
#include "joyinside_mutex.h"
#include "prox_wakeup_mic.h"
#include "dev_info.h"

#define PCM_FRAME_CNT (16)
#define DET_PCM_FRAME_CNT (8)

typedef struct 
{
    float data[PCM_FRAME_CNT];
    int write_index;     // 下一次写入的位置
    int count;          // 已存储的数据个数（≤ PCM_FRAME_CNT)
} rms_cache_t;

static struct 
{
    rms_cache_t rms1;
    rms_cache_t rms2;
    joyinside_mutex_t *mutex;
    prox_wakeup_rms_params rms_params;
} prox_wake_mic_params;

// 初始化缓存
static void init_cache(rms_cache_t* cache) 
{
    memset(cache->data, 0, sizeof(cache->data));
    cache->write_index = 0;
    cache->count = 0;
}

// 写入一个float数据
static void write_cache(rms_cache_t* cache, float rms) 
{
    cache->data[cache->write_index] = rms;
    cache->write_index = (cache->write_index + 1) % PCM_FRAME_CNT;
    if (cache->count < PCM_FRAME_CNT) {
        cache->count++;
    }
}

// 交换两个float值
static void float_swap(float *a, float *b) 
{
    float temp = *a;
    *a = *b;
    *b = temp;
}

// 快速排序分区函数（从大到小排序）
static int float_partition(float arr[], int low, int high) 
{
    float pivot = arr[high]; // 选择最后一个元素作为基准
    int i = low - 1;

    for (int j = low; j < high; j++) {
        if (arr[j] >= pivot) { // >= 保证从大到小排序
            i++;
            float_swap(&arr[i], &arr[j]);
        }
    }
    float_swap(&arr[i + 1], &arr[high]);
    return i + 1;
}

// 快速排序主函数
static void quick_sort_desc(float arr[], int low, int high) 
{
    if (low < high) {
        int pi = float_partition(arr, low, high);
        quick_sort_desc(arr, low, pi - 1);
        quick_sort_desc(arr, pi + 1, high);
    }
}

// 封装调用接口
static void sort_float_desc(float arr[], int len) 
{
    quick_sort_desc(arr, 0, len - 1);
}

static float calc_rms(uint8_t chn_cnt, uint8_t index, const int16_t *comb_pcm, int samples)
{
    double sum = 0, v = 0;
    const double scale = 1.0 / 32768.0;

    for (int i = 0; i < samples;) {
        v = (double)comb_pcm[index + i] * scale;
        sum += v * v;
        i += chn_cnt;
    }

    return sqrt(sum / (samples / chn_cnt));
}

static float get_ave_vol(float *vol, uint8_t len)
{
    double ave = 0;
    for (uint8_t i = 0; i < len; i++) {
        ave += vol[i];
    }
    ave = ave / len;

    return ave;
}

#define INVALID_RMS (0)
static float get_fitting_rms(float rms)
{
    if (prox_wake_mic_params.rms_params.fcun_type == RMS_FUNC_TYPE_LINEAR) {        //直线
        float k = prox_wake_mic_params.rms_params.param1 / 1.0, b = prox_wake_mic_params.rms_params.param2 / 100.0;
        double result = k * rms + b;
        return (float)result;
    } else {        //抛物线，暂没有产品支持
        return INVALID_RMS;
    }
}

static void update_rmses(float rms1, float rms2)
{
    write_cache(&prox_wake_mic_params.rms1, rms1);
    write_cache(&prox_wake_mic_params.rms2, rms2);
}

static void set_rms_params(void)
{
    prox_wake_mic_params.rms_params = rms_params_used;
    
    int err = get_info_by_key(JOYINSIDE_KV_DEV_MIC_RMS, 
        (char *)&(prox_wake_mic_params.rms_params),
        sizeof(prox_wake_mic_params.rms_params));
    
    if (err != 0) {
        rms_config_printf_vendor();
    }
    
    joyinside_log_info("Set rms params from kv err:%d, type:%d, p1:%0.2f, p2:%0.2f, p3:%0.2f\n", 
                        err,
                        prox_wake_mic_params.rms_params.fcun_type, prox_wake_mic_params.rms_params.param1 / 1.0, 
                        prox_wake_mic_params.rms_params.param2 / 100.0, prox_wake_mic_params.rms_params.param3 / 100.0);
    return;
}

int prox_wakeup_mic_init(void)
{
    set_rms_params();

    init_cache(&prox_wake_mic_params.rms1);
    init_cache(&prox_wake_mic_params.rms2);

    prox_wake_mic_params.mutex = joyinside_mutex_create();
    if (!prox_wake_mic_params.mutex) {
        joyinside_log_err("Create prox wakeup mic muetx failed.\n");
        return -1;
    }

    return 0;
}

int prox_wakeup_mic_deinit(void)
{
    if (prox_wake_mic_params.mutex) {
        joyinside_mutex_destory(prox_wake_mic_params.mutex);
        prox_wake_mic_params.mutex = NULL;
    }
    return 0;
}

#define MIC1_IDX (0)
#define MIC2_IDX (2)
void prox_wakeup_mic_update_rms(const int16_t *comb_mic_pcm, int samples, uint8_t chn_cnt)
{
    // static uint8_t cycle = 0;
    // static float rms[8];

    float rms1 = calc_rms(chn_cnt, MIC1_IDX, comb_mic_pcm, samples);
    float rms2 = calc_rms(chn_cnt, MIC2_IDX, comb_mic_pcm, samples);

    float fit1 = get_fitting_rms(rms1);
    float fit2 = get_fitting_rms(rms2);

    if (prox_wake_mic_params.mutex) {
        joyinside_mutex_lock(prox_wake_mic_params.mutex);
        update_rmses(fit1, fit2);
        joyinside_mutex_unlock(prox_wake_mic_params.mutex);
    }

    // joyinside_log_info("rms1:%0.5f, fit1:%0.2f", rms1, fit1);

    // if (cycle <= 7) {
    //     rms[cycle] = rms1;
    //     if (cycle == 7) {
    //         float ave = get_ave_vol(rms, 8);
    //         joyinside_log_info("rms_ave_8: %0.4f\n", ave);
    //     }
        
    // }
    // cycle = (cycle + 1) % 16;
}

static void printf_mic_volumes(const float *vol, int len)
{
    joyinside_log_info("mic vols: ");
    for (int i = 0; i < len; i++) {
        joyinside_log_info("%0.2f, ", vol[i]);
    }
    joyinside_log_info("\n, ");
}

float prox_wakeup_mic_get_fixed_rms(void)
{
    float fixed_rms = 0, rms1 = 0, rms2 = 0, rms1_buf[PCM_FRAME_CNT], rms2_buf[PCM_FRAME_CNT];

    joyinside_mutex_lock(prox_wake_mic_params.mutex);
    memcpy(rms1_buf, prox_wake_mic_params.rms1.data, (sizeof(float) * PCM_FRAME_CNT));
    memcpy(rms2_buf, prox_wake_mic_params.rms2.data, (sizeof(float) * PCM_FRAME_CNT));
    joyinside_mutex_unlock(prox_wake_mic_params.mutex);

    sort_float_desc(rms1_buf, PCM_FRAME_CNT);
    sort_float_desc(rms2_buf, PCM_FRAME_CNT);

    rms1 = get_ave_vol(rms1_buf, DET_PCM_FRAME_CNT);
    rms2 = get_ave_vol(rms2_buf, DET_PCM_FRAME_CNT);
    fixed_rms = rms1 >= rms2? rms1 : rms2;
    // printf_mic_volumes(rms1_buf, PCM_FRAME_CNT);
    // printf_mic_volumes(rms1_buf, DET_PCM_FRAME_CNT);
    
    return fixed_rms;
}

void prox_wakeup_mic_set_rms_params(const prox_wakeup_rms_params *params)
{
    if (memcmp(&prox_wake_mic_params.rms_params, params, sizeof(prox_wakeup_rms_params)) != 0) {
        prox_wake_mic_params.rms_params = *params;
        set_info_by_key(JOYINSIDE_KV_DEV_MIC_RMS, (char *)params, sizeof(prox_wakeup_rms_params));
    }
    
    joyinside_log_info("set rms type:%d, p1:%0.2f, p2:%0.2f, p3:%0.2f\n", params->fcun_type, 
                        params->param1/1.0, params->param2/100.0, params->param3/100.0);
}
