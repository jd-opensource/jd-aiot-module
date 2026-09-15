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

/* 工厂音频模块的日志标签。 */
static const char *TAG = "us673_factory";

/* 工厂音频模块的私有运行状态。 */
static struct
{
    SemaphoreHandle_t mutex;         /* 保护 RX 读取的工厂模式和波形相位。 */
    SemaphoreHandle_t ctrl_mutex;    /* 串行等待工厂控制完成。 */
    SemaphoreHandle_t ctrl_done;     /* 通知播放 actor 已完成工厂控制。 */
    uint32_t ctrl_seq;               /* 工厂控制请求序号。 */
    volatile uint32_t ctrl_done_seq; /* 最近完成的请求序号。 */
    volatile bool ctrl_status;       /* 最近一次工厂控制的结果。 */
    uint32_t loopback_drops;         /* 播放队列满导致的回环丢帧数。 */
    int tone;                        /* 当前工厂音频测试模式。 */
    int phase;                       /* 1 kHz 测试波形的当前相位。 */
} s_factory;

/* 1 kHz 正弦查找表：16 kHz、16 位、单声道。 */
static const int16_t FACTORY_SINE_1K_16K[16] =
{
    0, 12540, 23170, 30274, 32767, 30274, 23170, 12540,
    0, -12540, -23170, -30274, -32767, -30274, -23170, -12540,
};

/**
 * @brief 创建工厂模式锁与同步控制对象。
 * @return ESP_OK 表示成功，ESP_ERR_NO_MEM 表示对象创建失败。
 */
esp_err_t us673_factory_init(void)
{
    memset(&s_factory, 0, sizeof(s_factory));
    s_factory.mutex = xSemaphoreCreateMutex();
    s_factory.ctrl_mutex = xSemaphoreCreateMutex();
    s_factory.ctrl_done = xSemaphoreCreateBinary();

    /* 模式锁、控制锁或完成信号量任一创建失败时，释放已创建对象。 */
    if (!s_factory.mutex || !s_factory.ctrl_mutex || !s_factory.ctrl_done)
    {
        us673_factory_deinit();
        return ESP_ERR_NO_MEM;
    }

    return ESP_OK;
}

/**
 * @brief 删除工厂模式锁与同步对象，并恢复关闭态。
 * @return 无。
 */
void us673_factory_deinit(void)
{
    /* 模式互斥锁存在时才执行删除。 */
    if (s_factory.mutex)
    {
        vSemaphoreDelete(s_factory.mutex);
        s_factory.mutex = NULL;
    }

    /* 控制互斥锁存在时才执行删除。 */
    if (s_factory.ctrl_mutex)
    {
        vSemaphoreDelete(s_factory.ctrl_mutex);
        s_factory.ctrl_mutex = NULL;
    }

    /* 控制完成信号量存在时才执行删除。 */
    if (s_factory.ctrl_done)
    {
        vSemaphoreDelete(s_factory.ctrl_done);
        s_factory.ctrl_done = NULL;
    }

    s_factory.tone = FACTORY_TONE_OFF;
    s_factory.phase = 0;
}

static void factory_audio_lock(void);
static void factory_audio_unlock(void);

/**
 * @brief 查询工厂模式读取互斥锁是否已创建。
 * @return true 表示已就绪，false 表示未就绪。
 */
bool factory_audio_ready(void)
{
    return s_factory.mutex != NULL;
}

/**
 * @brief 在工厂锁内查询任一产测音频模式是否生效。
 * @return true 表示产测音频模式生效，false 表示关闭或未初始化。
 */
bool factory_audio_active(void)
{
    /* 模式互斥锁未创建时，工厂音频不可用。 */
    if (!s_factory.mutex)
    {
        return false;
    }

    factory_audio_lock();
    /* 当前是否处于任一开启的产测音频模式。 */
    bool active = s_factory.tone != FACTORY_TONE_OFF;
    factory_audio_unlock();
    return active;
}

/**
 * @brief 在工厂锁内查询当前是否为 MIC 到扬声器回环。
 * @return true 表示处于回环模式，false 表示其他模式或未初始化。
 */
bool factory_audio_loopback(void)
{
    /* 模式互斥锁未创建时，不能处于回环模式。 */
    if (!s_factory.mutex)
    {
        return false;
    }

    factory_audio_lock();
    /* 当前模式是否为 MIC 到扬声器回环。 */
    bool loopback = s_factory.tone == FACTORY_LOOPBACK;
    factory_audio_unlock();
    return loopback;
}

/**
 * @brief 获取保护工厂模式与正弦相位的互斥锁。
 * @return 无。
 */
static void factory_audio_lock(void)
{
    xSemaphoreTake(s_factory.mutex, portMAX_DELAY);
}

/**
 * @brief 释放保护工厂模式与正弦相位的互斥锁。
 * @return 无。
 */
static void factory_audio_unlock(void)
{
    xSemaphoreGive(s_factory.mutex);
}

/**
 * @brief 在产测模式吞掉唤醒，非回环模式同时要求 US673 退出录音。
 * @return true 表示已处理唤醒，false 表示不在产测模式。
 */
bool factory_audio_handle_wake(void)
{
    /* 未启用任何产测音频模式时，不接管唤醒。 */
    if (!factory_audio_active())
    {
        return false;
    }

    /* 非回环模式不需要持续录音，因此通知 US673 退出唤醒录音。 */
    if (!factory_audio_loopback())
    {
        (void)cias_send(BYLE_CODEC_EXIT_WAKE_UP, DEF_FILL, 0, NULL, NULL);
    }

    return true;
}

/**
 * @brief 将回环模式的上行 PCM 非阻塞投递给播放 actor。
 * @param data 上行 PCM 数据地址。
 * @param len 上行 PCM 数据字节数。
 * @return true 表示回环模式已接管数据，false 表示当前非回环模式。
 */
bool factory_audio_handle_pcm(const uint8_t *data, int len)
{
    /* 当前非回环模式时，不接管上行 PCM。 */
    if (!factory_audio_loopback())
    {
        return false;
    }

    /* 播放队列拒绝数据时，累计回环丢帧。 */
    if (!us673_play_factory_feed(data, (uint16_t)len))
    {
        /* 播放队列累计拒绝的回环帧数。 */
        uint32_t drops = ++s_factory.loopback_drops;

        /* 丢帧数满足“当前值与前一值按位与为零”时，按原策略输出告警。 */
        if ((drops & (drops - 1U)) == 0)
        {
            joyinside_log_warn(TAG, "Factory loopback queue full, drops=%u", (unsigned)drops);
        }
    }

    return true;
}

/**
 * @brief 按当前音调模式生成一次 US673 GET 所需的 16 kHz 单声道 PCM。
 * @param buf PCM 输出缓冲区。
 * @param cap 输出缓冲区容量，单位为字节。
 * @return 实际写入的 PCM 字节数。
 */
int factory_audio_fill_pcm(uint8_t *buf, int cap)
{
    /* 输出缓冲区可容纳的 16 位采样点数。 */
    int nsamp = cap / 2;
    /* 按 16 位采样访问输出缓冲区的指针。 */
    int16_t *samples = (int16_t *)buf;

    factory_audio_lock();

    /* 静音模式下将全部采样点清零。 */
    if (s_factory.tone == FACTORY_TONE_SILENCE)
    {
        memset(buf, 0, nsamp * 2);
    }
    /* 非静音模式下按查找表连续生成 1 kHz 正弦波。 */
    else
    {
        /* 当前待写入的采样点索引。 */
        for (int i = 0; i < nsamp; i++)
        {
            samples[i] = FACTORY_SINE_1K_16K[s_factory.phase];
            s_factory.phase = (s_factory.phase + 1) & 15;
        }
    }

    factory_audio_unlock();
    return nsamp * 2;
}

/**
 * @brief 在 OTA 等强制接管路径中只清除工厂模式标志。
 * @return 无。
 */
void factory_audio_force_off(void)
{
    factory_audio_lock();
    s_factory.tone = FACTORY_TONE_OFF;
    factory_audio_unlock();
}

/**
 * @brief 将工厂模式切换同步投递给唯一播放 actor。
 * @param mode 目标工厂音频模式。
 * @return true 表示 actor 成功应用模式，false 表示参数、投递或执行失败。
 */
bool us673_factory_request(int mode)
{
    /* 控制锁必须存在、完成信号量必须存在，且模式不得低于关闭态或高于回环态。 */
    if (!s_factory.ctrl_mutex || !s_factory.ctrl_done || mode < FACTORY_TONE_OFF ||
        mode > FACTORY_LOOPBACK)
    {
        return false;
    }

    /* 阶段一：串行化请求，清除上一轮通知并生成非零请求序号。 */
    xSemaphoreTake(s_factory.ctrl_mutex, portMAX_DELAY);

    /* 上一轮完成通知仍存在时，持续非阻塞取空。 */
    while (xSemaphoreTake(s_factory.ctrl_done, 0) == pdTRUE)
    {
    }

    /* 当前工厂控制请求的非零序号。 */
    uint32_t seq = ++s_factory.ctrl_seq;

    /* 序号递增回绕为零时，再递增一次以保持非零。 */
    if (seq == 0)
    {
        seq = ++s_factory.ctrl_seq;
    }

    /* 阶段二：把模式切换投递给播放 actor，并仅接受同序号完成结果。 */
    s_factory.ctrl_status = false;
    /* 工厂控制请求是否成功投递。 */
    bool posted = us673_play_factory_post_ctrl(mode, seq);
    /* 请求需已投递、限时收到通知、完成序号一致，且 actor 报告成功。 */
    bool completed = posted &&
                     xSemaphoreTake(s_factory.ctrl_done, pdMS_TO_TICKS(7000)) == pdTRUE &&
                     s_factory.ctrl_done_seq == seq && s_factory.ctrl_status;

    /* 阶段三：释放请求串行锁并返回 actor 的最终执行结果。 */
    xSemaphoreGive(s_factory.ctrl_mutex);
    return completed;
}

/**
 * @brief 由播放 actor 回填工厂控制结果并唤醒唯一等待者。
 * @param seq 已完成的工厂控制请求序号。
 * @param status 工厂控制的执行结果。
 * @return 无。
 */
void us673_factory_ctrl_complete(uint32_t seq, bool status)
{
    s_factory.ctrl_done_seq = seq;
    s_factory.ctrl_status = status;

    /* 完成信号量存在时，通知等待控制结果的线程。 */
    if (s_factory.ctrl_done)
    {
        xSemaphoreGive(s_factory.ctrl_done);
    }
}

/**
 * @brief 在播放 actor 上下文应用工厂模式。
 * @param mode 目标工厂音频模式。
 * @return 无。
 */
void us673_factory_apply(int mode)
{
    /* 关闭模式时，先清播放状态，再重启芯片恢复默认编解码。 */
    if (mode == FACTORY_TONE_OFF)
    {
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

    /* 启用模式时，统一清旧播放轮次，并切换为 16 kHz PCM 解码。 */
    factory_audio_lock();
    s_factory.phase = 0;
    play_factory_reset();

    /* CIAS 编解码配置载荷：类型、采样率及保留字段。 */
    uint8_t cfg[12] =
    {
        0
    };
    /* CIAS PCM 编解码类型值。 */
    uint32_t pcm = CIAS_DEC_TYPE_PCM;
    /* 工厂音频采样率，单位为 Hz。 */
    uint32_t sr = 16000;

    memcpy(cfg, &pcm, 4);
    memcpy(cfg + 4, &sr, 4);
    (void)cias_send(BYLE_CODEC_SET_DEC_TYPE, DEF_FILL, sizeof(cfg), cfg, NULL);

    /* 回环模式需额外切换 PCM 编码、开启录音并启动播放。 */
    if (mode == FACTORY_LOOPBACK)
    {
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
    /* 当前音调模式对应的日志文本。 */
    const char *label = s_factory.tone == FACTORY_TONE_1KHZ ? "1kHz" : "silence";

    (void)cias_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL, NULL);
    factory_audio_unlock();
    joyinside_log_info(TAG, "Factory audio started: %s", label);
}
