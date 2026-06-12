#include <math.h>
#include <stdbool.h>
#include <string.h>
#include "joyinside_log.h"
#include "joyinside_mutex.h"
#include "prox_wakeup_mic.h"

#define PCM_FRAME_CNT (16)
#define DET_PCM_FRAME_CNT (8)

#define SM_FACTOR (0.1)
#define SM_INIT_VAL (0.0f)

typedef struct 
{
    float data[PCM_FRAME_CNT];
    int write_index;     // 下一次写入的位置
    int count;          // 已存储的数据个数（≤ PCM_FRAME_CNT)
} rms_cache_t;

typedef struct {
    float alpha;       // 平滑系数(0,1]，越小越平滑
    float prev;        // 上一次平滑值
    int initialized;   // 是否已初始化
} rms_smoother;

static struct 
{
    rms_cache_t rsm1;
    rms_cache_t rsm2;
    rms_smoother sm1;
    rms_smoother sm2;
    joyinside_mutex_t *mutex;
} prox_wake_mic_params;

// 初始化缓存
void init_cache(rms_cache_t* cache) 
{
    memset(cache->data, 0, sizeof(cache->data));
    cache->write_index = 0;
    cache->count = 0;
}

// 写入一个float数据
void write_cache(rms_cache_t* cache, float rms) 
{
    cache->data[cache->write_index] = rms;
    cache->write_index = (cache->write_index + 1) % PCM_FRAME_CNT;
    if (cache->count < PCM_FRAME_CNT) {
        cache->count++;
    }
}

// 获取倒数第k个数据（k=1表示最新，k=2表示倒数第2，依此类推）
// 返回值：成功true，失败false（k超出范围）
bool get_last_kth(rms_cache_t* cache, int k, float* out) 
{
    if (k < 1 || k > cache->count) {
        return false;
    }
    // 最新数据的索引 = (write_index - 1 + PCM_FRAME_CNT) % PCM_FRAME_CNT
    int latestIndex = (cache->write_index - 1 + PCM_FRAME_CNT) % PCM_FRAME_CNT;
    // 倒数第k个的索引偏移
    int targetIndex = (latestIndex - (k - 1) + PCM_FRAME_CNT) % PCM_FRAME_CNT;
    *out = cache->data[targetIndex];
    return true;
}

// 读取倒数第6个到第13个（共8个数据），存入out数组（长度至少8）
// 返回值：实际读取到的个数（缓存不足时可能少于8）
int read_range_last_6_to_13(rms_cache_t* cache, float out[8]) 
{
    int count = 0;
    for (int k = 6; k <= 13; k++) {
        if (k > cache->count) {
            break;
        }
        float val;
        if (get_last_kth(cache, k, &val)) {
            out[count++] = val;
        }
    }
    return count;
}

// 初始化平滑器，alpha推荐0.01~0.3，这里使用0.1
static void rms_smoother_init(rms_smoother* s, float alpha, float init_value) 
{
    if (!s) return;
    if (alpha <= 0.0f) alpha = 0.01f;
    if (alpha > 1.0f) alpha = 1.0f;
    s->alpha = alpha;
    s->prev = init_value;
    s->initialized = 1;
}

// 对当前值应用指数滑动平滑
static float rms_smoother_apply(rms_smoother* s, float current) 
{
    if (!s) return current;
    if (!s->initialized) {
        s->prev = current;
        s->initialized = 1;
        return current;
    }
    float y = s->alpha * current + (1.0f - s->alpha) * s->prev;
    s->prev = y;
    return y;
}

static float calc_rms(uint8_t chn_cnt, uint8_t index, const int16_t *comb_pcm, int samples)
{
    double sum = 0;
    const double scale = 1.0 / 32768.0;

    for (int i = 0; i < samples;) {
        double v = (double)comb_pcm[index + i] * scale;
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

static float get_fitting_rms(float rms)
{
    double result = 188000.0f * rms  - 2109.82;    //y = 1.88 * x - 2109.82, 这里x乘以100000放大十万倍
    return (float)result;
}

static void update_rsms(float rsm1, float rsm2)
{
    write_cache(&prox_wake_mic_params.rsm1, rsm1);
    write_cache(&prox_wake_mic_params.rsm2, rsm2);
}

int prox_wakeup_mic_init(void)
{
    init_cache(&prox_wake_mic_params.rsm1);
    init_cache(&prox_wake_mic_params.rsm2);

    rms_smoother_init(&prox_wake_mic_params.sm1, SM_FACTOR, SM_INIT_VAL);
    rms_smoother_init(&prox_wake_mic_params.sm2, SM_FACTOR, SM_INIT_VAL);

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
void prox_wakeup_mic_update_volume(const int16_t *comb_mic_pcm, int samples, uint8_t chn_cnt)
{
    // static uint8_t cycle = 0;
    // static float rms[8];

    float rsm1 = calc_rms(chn_cnt, MIC1_IDX, comb_mic_pcm, samples);
    float rsm2 = calc_rms(chn_cnt, MIC2_IDX, comb_mic_pcm, samples);

    float fit1 = get_fitting_rms(rsm1);
    float fit2 = get_fitting_rms(rsm2);

    float rs1 = rms_smoother_apply(&prox_wake_mic_params.sm1, fit1);
    float rs2 = rms_smoother_apply(&prox_wake_mic_params.sm2, fit2);

    if (prox_wake_mic_params.mutex) {
        joyinside_mutex_lock(prox_wake_mic_params.mutex);
        update_rsms(rs1, rs2);
        joyinside_mutex_unlock(prox_wake_mic_params.mutex);
    }

    // joyinside_log_info("rsm1:%0.5f, fit1:%0.2f, rs1:%0.2f", rsm1, fit1, rs1);

    // if (cycle <= 7) {
    //     rms[cycle] = rsm1;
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

float prox_wakeup_mic_get_fixed_rsm(void)
{
    float fixed_rsm = 0, rsm1 = 0, rsm2 = 0, rms1_buf[DET_PCM_FRAME_CNT], rms2_buf[DET_PCM_FRAME_CNT];
    joyinside_mutex_lock(prox_wake_mic_params.mutex);
    int cnt1 = read_range_last_6_to_13(&prox_wake_mic_params.rsm1, rms1_buf);
    int cnt2 = read_range_last_6_to_13(&prox_wake_mic_params.rsm2, rms2_buf);
    rsm1 = get_ave_vol(rms1_buf, cnt1);
    rsm2 = get_ave_vol(rms2_buf, cnt2);
    fixed_rsm = rsm1 >= rsm2? rsm1 : rsm2;
    // printf_mic_volumes(prox_wake_mic_params.rsm1.data, PCM_FRAME_CNT);
    // printf_mic_volumes(rms1_buf, DET_PCM_FRAME_CNT);
    joyinside_mutex_unlock(prox_wake_mic_params.mutex);
    return fixed_rsm;
}