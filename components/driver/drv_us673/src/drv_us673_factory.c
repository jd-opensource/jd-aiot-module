/*
 * US673 产线音频测试模块。
 *
 * 本模块拥有产测模式、1 kHz 波形相位和模式互斥锁。静音/音调模式在 US673 发出 GET
 * 时即时生成单声道 PCM；回环模式把上行 PCM 经播放引擎队列送回下行，避免 CIAS RX
 * 任务直接改写共享播放环。
 *
 * 退出产测会给 US673 断电重启并恢复正常 MP3/OPUS 配置，因此调用方必须通过核心门面
 * 完成跨模式准入，不能直接调用 us673_factory_apply。
 */
#include "drv_us673.h"

#include <string.h>

#include "joyinside_log.h"

static const char *TAG = "us673_factory";

/* 工厂音频模块独占测试模式、波形相位和回环锁。 */
static struct {
    SemaphoreHandle_t mutex;        /* 保护RX读取的工厂模式和波形相位 */
    SemaphoreHandle_t ctrl_mutex;   /* 串行等待工厂控制完成 */
    SemaphoreHandle_t ctrl_done;    /* 播放actor完成工厂控制的通知 */
    uint32_t ctrl_seq;              /* 工厂控制请求序号 */
    volatile uint32_t ctrl_done_seq;/* 最近完成的请求序号 */
    volatile bool ctrl_status;      /* 最近控制结果 */
    uint32_t loopback_drops;        /* 播放队列满导致的回环丢帧数 */
    int tone;                       /* 当前工厂音频测试模式 */
    int phase;                      /* 1kHz测试波形当前相位 */
} s_factory;

/* 1kHz正弦查找表：16kHz、16位、单声道。 */
static const int16_t FACTORY_SINE_1K_16K[16] = {
    0, 12540, 23170, 30274, 32767, 30274, 23170, 12540,
    0, -12540, -23170, -30274, -32767, -30274, -23170, -12540,
};

/* 创建工厂模式锁与同步控制对象。 */
esp_err_t us673_factory_init(void)
{
    memset(&s_factory, 0, sizeof(s_factory));
    s_factory.mutex = xSemaphoreCreateMutex();
    s_factory.ctrl_mutex = xSemaphoreCreateMutex();
    s_factory.ctrl_done = xSemaphoreCreateBinary();
    if (!s_factory.mutex || !s_factory.ctrl_mutex || !s_factory.ctrl_done) {
        us673_factory_deinit();
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

/* 删除工厂模式锁与同步对象，并恢复关闭态。 */
void us673_factory_deinit(void)
{
    if (s_factory.mutex) {
        vSemaphoreDelete(s_factory.mutex);
        s_factory.mutex = NULL;
    }
    if (s_factory.ctrl_mutex) {
        vSemaphoreDelete(s_factory.ctrl_mutex);
        s_factory.ctrl_mutex = NULL;
    }
    if (s_factory.ctrl_done) {
        vSemaphoreDelete(s_factory.ctrl_done);
        s_factory.ctrl_done = NULL;
    }
    s_factory.tone = FACTORY_TONE_OFF;
    s_factory.phase = 0;
}

static void factory_audio_lock(void);
static void factory_audio_unlock(void);

/* 查询工厂模块用于模式读取的互斥锁是否已创建。 */
bool factory_audio_ready(void)
{
    return s_factory.mutex != NULL;
}

/* 在工厂锁内查询任一产测音频模式是否生效。 */
bool factory_audio_active(void)
{
    if (!s_factory.mutex) {
        return false;
    }
    factory_audio_lock();
    bool active = s_factory.tone != FACTORY_TONE_OFF;
    factory_audio_unlock();
    return active;
}

/* 在工厂锁内查询当前是否为 MIC 到扬声器回环。 */
bool factory_audio_loopback(void)
{
    if (!s_factory.mutex) {
        return false;
    }
    factory_audio_lock();
    bool loopback = s_factory.tone == FACTORY_LOOPBACK;
    factory_audio_unlock();
    return loopback;
}

/* 获取保护工厂模式与正弦相位的互斥锁。 */
static void factory_audio_lock(void)
{
    xSemaphoreTake(s_factory.mutex, portMAX_DELAY);
}

/* 释放保护工厂模式与正弦相位的互斥锁。 */
static void factory_audio_unlock(void)
{
    xSemaphoreGive(s_factory.mutex);
}

/* 在产测模式吞掉唤醒；非回环模式同时要求 US673 退出录音。 */
bool factory_audio_handle_wake(void)
{
    if (!factory_audio_active()) {
        return false;
    }
    if (!factory_audio_loopback()) {
        (void)cias_send(BYLE_CODEC_EXIT_WAKE_UP, DEF_FILL, 0, NULL, NULL);
    }
    return true;
}

/* 将回环模式的上行 PCM 非阻塞投递给播放 actor。 */
bool factory_audio_handle_pcm(const uint8_t *data, int len)
{
    if (!factory_audio_loopback()) {
        return false;
    }
    if (!us673_play_factory_feed(data, (uint16_t)len)) {
        uint32_t drops = ++s_factory.loopback_drops;
        if ((drops & (drops - 1U)) == 0) {
            joyinside_log_warn(TAG, "Factory loopback queue full, drops=%u", (unsigned)drops);
        }
    }
    return true;
}

/* 按当前音调模式生成一次 US673 GET 所需的 16 kHz 单声道 PCM。 */
int factory_audio_fill_pcm(uint8_t *buf, int cap)
{
    int nsamp = cap / 2;
    int16_t *samples = (int16_t *)buf;
    factory_audio_lock();
    if (s_factory.tone == FACTORY_TONE_SILENCE) {
        memset(buf, 0, nsamp * 2);
    } else {
        for (int i = 0; i < nsamp; i++) {
            samples[i] = FACTORY_SINE_1K_16K[s_factory.phase];
            s_factory.phase = (s_factory.phase + 1) & 15;
        }
    }
    factory_audio_unlock();
    return nsamp * 2;
}

/* 在 OTA 等强制接管路径中只清除工厂模式标志。 */
void factory_audio_force_off(void)
{
    factory_audio_lock();
    s_factory.tone = FACTORY_TONE_OFF;
    factory_audio_unlock();
}

/* 将工厂模式切换同步投递给唯一播放actor。
 * 调用线程只等待结果，不再直接重置播放环或播放器状态。序号用于忽略迟到通知。 */
bool us673_factory_request(int mode)
{
    if (!s_factory.ctrl_mutex || !s_factory.ctrl_done || mode < FACTORY_TONE_OFF ||
        mode > FACTORY_LOOPBACK) {
        return false;
    }
    /* 阶段一：串行化请求，清除上一轮通知并生成非零请求序号。 */
    xSemaphoreTake(s_factory.ctrl_mutex, portMAX_DELAY);
    while (xSemaphoreTake(s_factory.ctrl_done, 0) == pdTRUE) {
    }
    uint32_t seq = ++s_factory.ctrl_seq;
    if (seq == 0) {
        seq = ++s_factory.ctrl_seq;
    }
    /* 阶段二：把模式切换投递给播放 actor，并仅接受同序号完成结果。 */
    s_factory.ctrl_status = false;
    bool posted = us673_play_factory_post_ctrl(mode, seq);
    bool completed = posted &&
                     xSemaphoreTake(s_factory.ctrl_done, pdMS_TO_TICKS(7000)) == pdTRUE &&
                     s_factory.ctrl_done_seq == seq && s_factory.ctrl_status;
    /* 阶段三：释放请求串行锁并返回 actor 的最终执行结果。 */
    xSemaphoreGive(s_factory.ctrl_mutex);
    return completed;
}

/* 由播放actor回填工厂控制结果并唤醒唯一等待者。 */
void us673_factory_ctrl_complete(uint32_t seq, bool status)
{
    s_factory.ctrl_done_seq = seq;
    s_factory.ctrl_status = status;
    if (s_factory.ctrl_done) {
        xSemaphoreGive(s_factory.ctrl_done);
    }
}

/* 在播放actor上下文应用工厂模式，确保只有actor修改共享播放状态。 */
void us673_factory_apply(int mode)
{
    /* 阶段一：关闭模式先由 actor 清播放状态，再重启芯片恢复默认编解码。 */
    if (mode == FACTORY_TONE_OFF) {
        factory_audio_lock();
        s_factory.tone = FACTORY_TONE_OFF;
        s_factory.phase = 0;
        play_factory_reset();
        factory_audio_unlock();

        joyinside_log_info(TAG, "Factory audio exit: power-cycling US673");
        drv_us673_power_off();
        vTaskDelay(pdMS_TO_TICKS(300));
        drv_us673_power_on();
        vTaskDelay(pdMS_TO_TICKS(500));
        cias_config_after_ready();
        joyinside_log_info(TAG, "Factory audio exit: US673 restarted and reconfigured");
        return;
    }

    /* 阶段二：启用模式统一清旧播放轮次，并切换为 16 kHz PCM 解码。 */
    factory_audio_lock();
    s_factory.phase = 0;
    play_factory_reset();

    uint8_t cfg[12] = {0};
    uint32_t pcm = CIAS_DEC_TYPE_PCM;
    uint32_t sr = 16000;
    memcpy(cfg, &pcm, 4);
    memcpy(cfg + 4, &sr, 4);
    (void)cias_send(BYLE_CODEC_SET_DEC_TYPE, DEF_FILL, sizeof(cfg), cfg, NULL);

    /* 阶段三：回环额外切 PCM 编码并开麦；音调/静音只启动播放器。 */
    if (mode == FACTORY_LOOPBACK) {
        s_factory.tone = FACTORY_LOOPBACK;
        memset(cfg, 0, sizeof(cfg));
        memcpy(cfg, &pcm, 4);
        memcpy(cfg + 4, &sr, 4);
        (void)cias_send(BYLE_CODEC_SET_ENC_TYPE, DEF_FILL, sizeof(cfg), cfg, NULL);
        (void)cias_send(BYLE_CODEC_SET_ENTER_WAKE_UP, DEF_FILL, 0, NULL, NULL);
        (void)cias_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL, NULL);
        factory_audio_unlock();
        joyinside_log_info(TAG, "Factory MIC->SPK loopback started");
        return;
    }

    s_factory.tone = (mode == FACTORY_TONE_SILENCE) ?
                     FACTORY_TONE_SILENCE : FACTORY_TONE_1KHZ;
    const char *label = s_factory.tone == FACTORY_TONE_1KHZ ? "1kHz" : "silence";
    (void)cias_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL, NULL);
    factory_audio_unlock();
    joyinside_log_info(TAG, "Factory audio started: %s", label);
}
