/*
 * US673 产线音频测试模块。
 *
 * 本模块持有产测模式、1 kHz 波形相位和模式锁。静音/音调模式在 US673 发 GET 时即时生成
 * 单声道 PCM；回环模式把上行 PCM 经播放引擎队列送回下行，因此 CIAS RX 任务不用直接
 * 改共享播放环。退出产测要给 US673 断电重启并恢复默认 MP3/OPUS 配置，所以调用方必须
 * 先过核心门面的跨模式检查，不能直接调用 us673_factory_apply。
 */
#include "drv_us673.h"

#include <string.h>

#include "joyinside_log.h"

/* 日志标签。 */
static const char *TAG = "us673_factory";

/* 等播放 actor 完成一次工厂控制的上限，单位毫秒。 */
#define FACTORY_CTRL_TIMEOUT_MS      7000
/* 退出产测断电后等 US673 稳定下来的时间，单位毫秒。 */
#define FACTORY_REBOOT_SETTLE_MS     300
/* 产测音频采样率，单位 Hz。 */
#define FACTORY_PCM_RATE_HZ          16000
/* CIAS 编解码配置载荷长度：类型、采样率各 4 字节，其余保留。 */
#define FACTORY_CODEC_CFG_LEN        12
/* 1 kHz 查找表的采样点数。 */
#define FACTORY_SINE_POINTS          16

/* 工厂音频模块的私有运行状态。 */
static struct
{
    SemaphoreHandle_t mutex;         /* 保护 RX 读取的工厂模式和波形相位 */
    SemaphoreHandle_t ctrl_done;     /* 通知播放 actor 已完成工厂控制 */
    uint32_t ctrl_seq;               /* 工厂控制请求序号 */
    volatile uint32_t ctrl_done_seq; /* 最近完成的请求序号 */
    volatile bool ctrl_status;       /* 最近一次工厂控制的结果 */
    uint32_t loopback_drops;         /* 播放队列满导致的回环丢帧数 */
    int tone;                        /* 当前产测音频模式 */
    int phase;                       /* 1 kHz 测试波形的当前相位 */
} s_factory;

/* 1 kHz 正弦查找表：16 kHz、16 位、单声道。 */
static const int16_t FACTORY_SINE_1K_16K[FACTORY_SINE_POINTS] =
{
    0, 12540, 23170, 30274, 32767, 30274, 23170, 12540,
    0, -12540, -23170, -30274, -32767, -30274, -23170, -12540,
};

/* 拿保护工厂模式和正弦相位的锁。 */
static void factory_audio_lock(void)
{
    xSemaphoreTake(s_factory.mutex, portMAX_DELAY);
}

/* 松开保护工厂模式和正弦相位的锁。 */
static void factory_audio_unlock(void)
{
    xSemaphoreGive(s_factory.mutex);
}

/**
 * @brief 查询工厂模式锁是否已经创建
 * @return true 表示已就绪，false 表示还没就绪
 */
bool factory_audio_ready(void)
{
    return s_factory.mutex != NULL;
}

/**
 * @brief 在工厂锁内查询是否有任一产测音频模式在跑
 * @return true 表示有产测音频模式在跑，false 表示关闭或没初始化
 */
bool factory_audio_active(void)
{
    /* 模式锁还没建出来时，产测音频不可用。 */
    if (!s_factory.mutex)
    {
        return false;
    }

    factory_audio_lock();
    bool active = s_factory.tone != FACTORY_TONE_OFF; /* 当前是否有产测音频模式在跑 */
    factory_audio_unlock();
    return active;
}

/**
 * @brief 在工厂锁内查询当前是否 MIC 到扬声器回环
 * @return true 表示处于回环模式，false 表示其他模式或没初始化
 */
bool factory_audio_loopback(void)
{
    /* 模式锁还没建出来时，不可能处于回环模式。 */
    if (!s_factory.mutex)
    {
        return false;
    }

    factory_audio_lock();
    bool loopback = s_factory.tone == FACTORY_LOOPBACK; /* 当前模式是否为 MIC 到扬声器回环 */
    factory_audio_unlock();
    return loopback;
}

/* 音调模式在日志里的名字：静音模式打 silence，其余打 1kHz。 */
static const char *factory_tone_label(int mode)
{
    return mode == FACTORY_TONE_SILENCE ? "silence" : "1kHz";
}

/* 按 CIAS 约定填编解码配置载荷：先是类型，再是采样率，其余字段保留为 0。 */
static void factory_fill_codec_cfg(uint8_t *cfg)
{
    uint32_t pcm = CIAS_DEC_TYPE_PCM;    /* CIAS PCM 编解码类型值 */
    uint32_t rate = FACTORY_PCM_RATE_HZ; /* 产测音频采样率 */
    memset(cfg, 0, FACTORY_CODEC_CFG_LEN);
    memcpy(cfg, &pcm, sizeof(pcm));
    memcpy(cfg + sizeof(pcm), &rate, sizeof(rate));
}

/**
 * @brief 按当前音调模式生成一次 US673 GET 要的 16 kHz 单声道 PCM
 * @param[out] buf PCM 输出缓冲区
 * @param[in] cap 输出缓冲区容量，单位字节
 * @return 实际写入的 PCM 字节数
 */
int factory_audio_fill_pcm(uint8_t *buf, int cap)
{
    int nsamp = cap / 2;               /* 输出缓冲区能放下的 16 位采样点数 */
    int16_t *samples = (int16_t *)buf; /* 按 16 位采样访问输出缓冲区 */

    factory_audio_lock();

    /* 静音模式把全部采样点清零。 */
    if (s_factory.tone == FACTORY_TONE_SILENCE)
    {
        memset(buf, 0, nsamp * 2);
    }
    /* 其余模式按查找表连续铺 1 kHz 正弦波。 */
    else
    {
        for (int i = 0; i < nsamp; i++)
        {
            samples[i] = FACTORY_SINE_1K_16K[s_factory.phase];
            s_factory.phase = (s_factory.phase + 1) & (FACTORY_SINE_POINTS - 1);
        }
    }

    factory_audio_unlock();
    return nsamp * 2;
}

/**
 * @brief 产测模式下拦下唤醒；非回环模式还要让 US673 退出录音
 * @return true 表示本模块已经处理掉这个唤醒，false 表示当前不在产测模式
 */
bool factory_audio_handle_wake(void)
{
    /* 没有任何产测音频模式在跑时，不拦唤醒。 */
    if (!factory_audio_active())
    {
        return false;
    }

    /* 非回环模式不需要一直录音，让 US673 退出唤醒录音。 */
    if (!factory_audio_loopback())
    {
        (void)cias_send(BYLE_CODEC_EXIT_WAKE_UP, DEF_FILL, 0, NULL, NULL);
    }

    return true;
}

/**
 * @brief 把回环模式的上行 PCM 非阻塞交给播放 actor
 * @param[in] data 上行 PCM 数据地址
 * @param[in] len 上行 PCM 数据字节数
 * @return true 表示回环模式已经用掉这份数据，false 表示当前不是回环模式
 */
bool factory_audio_handle_pcm(const uint8_t *data, int len)
{
    /* 当前不是回环模式时，不碰上行 PCM。 */
    if (!factory_audio_loopback())
    {
        return false;
    }

    /* 播放队列拒收时累计回环丢帧数。 */
    if (!us673_play_factory_feed(data, (uint16_t)len))
    {
        uint32_t drops = ++s_factory.loopback_drops; /* 播放队列累计拒收的回环帧数 */

        /* 丢帧数是 2 的幂时打一次日志，避免刷屏。 */
        if ((drops & (drops - 1U)) == 0)
        {
            joyinside_log_warn(TAG, "Factory loopback queue full, drops=%u", (unsigned)drops);
        }
    }

    return true;
}

/**
 * @brief OTA 等强制路径下只清掉工厂模式标志，不碰播放状态
 * @return 无
 */
void factory_audio_force_off(void)
{
    factory_audio_lock();
    s_factory.tone = FACTORY_TONE_OFF;
    factory_audio_unlock();
}

/* 退出产测：清掉播放状态后给 US673 断电重启，恢复默认编解码配置。 */
static void factory_apply_off(void)
{
    factory_audio_lock();
    s_factory.tone = FACTORY_TONE_OFF;
    s_factory.phase = 0;
    play_factory_reset();
    factory_audio_unlock();

    joyinside_log_info(TAG, "Factory audio exit: power-cycling US673");
    drv_us673_power_off();
    vTaskDelay(pdMS_TO_TICKS(FACTORY_REBOOT_SETTLE_MS));
    drv_us673_power_on();
    cias_config_after_ready();
    joyinside_log_info(TAG, "Factory audio exit: US673 restarted and reconfigured");
}

/* 回环模式：上行也切 PCM，直接进采集，然后启动播放。 */
static void factory_apply_loopback(const uint8_t *cfg)
{
    s_factory.tone = FACTORY_LOOPBACK;
    (void)cias_send(BYLE_CODEC_SET_ENC_TYPE, DEF_FILL, FACTORY_CODEC_CFG_LEN, cfg, NULL);
    (void)cias_send(BYLE_CODEC_SET_ENTER_WAKE_UP, DEF_FILL, 0, NULL, NULL);
    (void)cias_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL, NULL);
}

/* 静音或 1 kHz 模式：记下模式后启动播放，数据等 US673 来 GET 时现生成。 */
static void factory_apply_tone(int mode)
{
    s_factory.tone = (mode == FACTORY_TONE_SILENCE) ? FACTORY_TONE_SILENCE : FACTORY_TONE_1KHZ;
    (void)cias_send(BYLE_CODEC_NET_PLAY_START_CODEC, DEF_FILL, 0, NULL, NULL);
}

/**
 * @brief 在播放 actor 里切换产测音频模式
 * @param[in] mode 目标产测音频模式
 * @return 无
 */
void us673_factory_apply(int mode)
{
    /* 退出产测要断电重启，单独走一条路。 */
    if (mode == FACTORY_TONE_OFF)
    {
        factory_apply_off();
        return;
    }

    uint8_t cfg[FACTORY_CODEC_CFG_LEN]; /* CIAS 编解码配置载荷：类型、采样率、保留字段 */
    bool loopback = mode == FACTORY_LOOPBACK; /* 本次是否切到回环模式 */

    /* 先清旧播放轮次，再把下行解码切到 16 kHz PCM。 */
    factory_audio_lock();
    s_factory.phase = 0;
    play_factory_reset();
    factory_fill_codec_cfg(cfg);
    (void)cias_send(BYLE_CODEC_SET_DEC_TYPE, DEF_FILL, FACTORY_CODEC_CFG_LEN, cfg, NULL);

    /* 回环和音调两条路的启动命令不同。 */
    if (loopback)
    {
        factory_apply_loopback(cfg);
    }
    else
    {
        factory_apply_tone(mode);
    }
    factory_audio_unlock();

    /* 控制帧发完之后才打启动日志，两条路的文案不同。 */
    if (loopback)
    {
        joyinside_log_info(TAG, "Factory MIC->SPK loopback started");
    }
    else
    {
        joyinside_log_info(TAG, "Factory audio started: %s", factory_tone_label(mode));
    }
}

/**
 * @brief 把工厂模式切换同步交给唯一的播放 actor 执行
 * @param[in] mode 目标产测音频模式
 * @return true 表示 actor 成功切换，false 表示参数、投递或执行失败
 */
bool us673_factory_request(int mode)
{
    /* 完成信号量必须存在，模式必须在关闭到回环之间。 */
    if (!s_factory.ctrl_done || mode < FACTORY_TONE_OFF || mode > FACTORY_LOOPBACK)
    {
        return false;
    }

    /* 核心门面用 transitioning 保证同一时刻只有一个等待者，这里先清掉上一轮通知。 */
    while (xSemaphoreTake(s_factory.ctrl_done, 0) == pdTRUE)
    {
    }

    uint32_t seq = ++s_factory.ctrl_seq; /* 本次请求的非零序号 */

    /* 序号自增回绕成 0 时再自增一次，保证序号非零。 */
    if (seq == 0)
    {
        seq = ++s_factory.ctrl_seq;
    }

    /* 把模式切换投给播放 actor，只认同序号、且 actor 报告成功的完成通知。 */
    s_factory.ctrl_status = false;
    bool posted = us673_play_factory_post_ctrl(mode, seq); /* 请求是否投递成功 */
    bool completed = posted &&
                     xSemaphoreTake(s_factory.ctrl_done, pdMS_TO_TICKS(FACTORY_CTRL_TIMEOUT_MS)) == pdTRUE &&
                     s_factory.ctrl_done_seq == seq && s_factory.ctrl_status;
    return completed;
}

/**
 * @brief 由播放 actor 回填工厂控制结果，并叫醒唯一的等待者
 * @param[in] seq 已完成的工厂控制请求序号
 * @param[in] status 工厂控制的执行结果
 * @return 无
 */
void us673_factory_ctrl_complete(uint32_t seq, bool status)
{
    s_factory.ctrl_done_seq = seq;
    s_factory.ctrl_status = status;

    /* 完成信号量还在时，通知等结果的线程。 */
    if (s_factory.ctrl_done)
    {
        xSemaphoreGive(s_factory.ctrl_done);
    }
}

/**
 * @brief 创建工厂模式锁和同步控制对象
 * @return ESP_OK 表示成功，ESP_ERR_NO_MEM 表示对象创建失败
 */
esp_err_t us673_factory_init(void)
{
    memset(&s_factory, 0, sizeof(s_factory));
    s_factory.mutex = xSemaphoreCreateMutex();
    s_factory.ctrl_done = xSemaphoreCreateBinary();

    /* 模式锁或完成信号量有任一个没建出来，就回收已建的对象。 */
    if (!s_factory.mutex || !s_factory.ctrl_done)
    {
        us673_factory_deinit();
        return ESP_ERR_NO_MEM;
    }

    return ESP_OK;
}

/**
 * @brief 删除工厂模式锁和同步对象，并把模式恢复到关闭
 * @return 无
 */
void us673_factory_deinit(void)
{
    /* 模式锁已经创建过才需要删。 */
    if (s_factory.mutex)
    {
        vSemaphoreDelete(s_factory.mutex);
        s_factory.mutex = NULL;
    }

    /* 控制完成信号量已经创建过才需要删。 */
    if (s_factory.ctrl_done)
    {
        vSemaphoreDelete(s_factory.ctrl_done);
        s_factory.ctrl_done = NULL;
    }

    s_factory.tone = FACTORY_TONE_OFF;
    s_factory.phase = 0;
}
