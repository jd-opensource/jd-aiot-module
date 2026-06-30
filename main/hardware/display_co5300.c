/**
 * display_co5300.c
 *
 * CO5300 QSPI AMOLED + CHSC6417 触摸 的 ESP-IDF 板级集成（ZYXM2604-01）。
 * 显示走乐鑫官方组件 esp_lcd_co5300（QSPI panel_io + DMA），为后续 LVGL 打底。
 *
 * 引脚（原理图 SCH_ZYXM2604-01VS1.0，第 9/12 页）：
 *   显示 QSPI:  CLK=IO13  IO0=IO14  IO1=IO21  IO2=IO47  IO3=IO48
 *               CS=IO6    RST=IO5   TE=IO16
 *   屏供电:     OLED_VBAT_EN=IO41（经 Qd1 P-MOS 给屏 VBAT，高有效）
 *               另需主板 DCDC_5V_EN=IO8 已在 app_main 拉高
 *   触摸 I2C:   SCL=IO1   SDA=IO4   INT=IO2   RST=IO42   从机地址 0x2E(7bit)
 *
 * 低功耗（硬件就绪后再接 sleep 触发）：
 *   灭屏省电 display_co5300_screen_power(false)：关显示并拉低 OLED_VBAT_EN 断屏电；
 *   触摸 INT(IO2) 唤醒 ESP32 后，display_co5300_screen_power(true) 重新上电点屏。
 */

#include "display_co5300.h"            // 本模块对外接口声明（init / screen_power / backlight 等）

#include "freertos/FreeRTOS.h"        // FreeRTOS 基础类型与 pdMS_TO_TICKS 等宏
#include "freertos/task.h"            // 任务创建 xTaskCreate、延时 vTaskDelay
#include "freertos/semphr.h"          // 二值信号量（刷屏完成同步用）

#include "driver/gpio.h"              // GPIO 配置/电平：屏复位、VBAT 使能、触摸复位
#include "driver/spi_master.h"        // SPI 主机：QSPI 总线初始化
#include "driver/i2c.h"               // legacy I2C 驱动：新版 i2c_master 在本板数据事务全 INVALID_STATE，改用 legacy
#include "driver/rtc_io.h"            // RTC GPIO：睡眠时把 IO2 切到 RTC 域作唤醒源
#include "esp_sleep.h"                // esp_sleep_enable_ext1_wakeup：配 deep-sleep 唤醒
#include "esp_heap_caps.h"            // heap_caps_malloc：分配内部 DMA 缓冲
#include "esp_lcd_panel_io.h"         // esp_lcd 面板 IO 层（panel_io_spi）
#include "esp_lcd_panel_ops.h"        // esp_lcd 面板操作：reset/init/draw_bitmap/disp_on_off
#include "esp_lcd_co5300.h"           // 官方 CO5300 驱动：建面板 + QSPI 配置宏 + 亮度接口
#include "esp_log.h"                  // ESP_LOGI/E 日志

static const char *TAG = "co5300";    // 本模块所有日志统一用的 tag，串口里 grep "co5300" 即可

/* ---------------- 引脚定义 ---------------- */
/* 以下宏把原理图网络名固化成 ESP32-S3 的 GPIO 编号，改板子只需改这里 */
#define PIN_OLED_CLK     GPIO_NUM_13  // QSPI 时钟 SCLK
#define PIN_OLED_IO0     GPIO_NUM_14  // QSPI 数据线 D0（单线模式下兼作 MOSI）
#define PIN_OLED_IO1     GPIO_NUM_21  // QSPI 数据线 D1
#define PIN_OLED_IO2     GPIO_NUM_47  // QSPI 数据线 D2
#define PIN_OLED_IO3     GPIO_NUM_48  // QSPI 数据线 D3
#define PIN_OLED_CS      GPIO_NUM_6   // 片选（低有效，由 panel_io 驱动自动管理）
#define PIN_OLED_RST     GPIO_NUM_5   // 屏硬复位（低有效，复位脉冲由驱动发）
#define PIN_OLED_TE      GPIO_NUM_16  // 撕裂同步 TE（本 demo 暂未用，留作防撕裂）
#define PIN_OLED_VBAT_EN GPIO_NUM_41  // 屏 VBAT 供电使能（高有效，经 P-MOS 给屏上电）

#define PIN_TP_SCL       GPIO_NUM_1   // 触摸 I2C 时钟
#define PIN_TP_SDA       GPIO_NUM_4   // 触摸 I2C 数据
#define PIN_TP_INT       GPIO_NUM_2   // 触摸中断（低功耗时作 deep-sleep 唤醒源，本文件暂未用）
#define PIN_TP_RST       GPIO_NUM_42  // 触摸芯片复位（低有效）

#define LCD_HOST          SPI2_HOST   // 用 SPI2 外设（SPI3 也可，避开被占用的外设）
#define LCD_H_RES         466         // 面板宽（像素）
#define LCD_V_RES         466         // 面板高（像素）
#define LCD_COL_OFFSET    6           // 可见区列起始偏移（CO5300 1.43"屏：可见列 6..471）
#define LCD_BIT_PER_PIXEL 16          // 每像素位数：16 = RGB565
/* QSPI 像素时钟：拉到 S3 GPSPI 上限 80MHz 追求刷新率；若上真机不稳/花屏可降到 60/40MHz。 */
#define LCD_PCLK_HZ      (80 * 1000 * 1000)

#define TP_I2C_PORT      I2C_NUM_0    // 触摸用 I2C0 控制器
#define TP_I2C_ADDR      0x2E         // CHSC6417 从机地址：厂家给的 0x5c 是 8bit 写地址，7bit = 0x5c>>1 = 0x2E
#define TP_I2C_HZ        (100 * 1000) // I2C 速率 100kHz（标准模式）。CHSC6x 读数据会拉长时钟，400k 易致读事务被硬件 SCL 超时判失败(INVALID_STATE)，降到 100k 给余量

static esp_lcd_panel_handle_t s_panel;        // 面板句柄，建对象后全程复用（断电恢复不重建）
static SemaphoreHandle_t s_flush_done;        // 刷屏完成计数信号量：每带 DMA 传完 give 一次，整帧结束统一 take
static SemaphoreHandle_t s_te_sem;            // TE(撕裂同步)信号量：面板每帧 vblank 来一个 TE 脉冲 give
static i2c_port_t s_tp_port = TP_I2C_PORT;    // 触摸 I2C 端口（legacy 驱动按端口号操作）
static TaskHandle_t s_touch_task;             // 触摸任务句柄：TP_INT 中断里 notify 它来读
static bool s_tp_pressed;                     // 触摸按下态：用于检测一次完整点击(按下→抬手)
static bool s_tp_sleep_armed;                 // 是否允许"点击进睡眠"(触摸唤醒后的第一下只解锁、不睡)
static bool s_screen_on;                      // 屏是否处于上电点亮状态（供电源/背光/demo 互相协调）
static uint8_t s_brightness = 100;            // 记忆当前亮度，断电恢复点屏后沿用此值

/*
 * DMA 刷屏完成回调（在 SPI 中断上下文执行）。
 * esp_lcd 把一帧像素经 DMA 发完后会调它；我们 give 信号量，让 demo 任务知道“可以画下一帧了”。
 * 后续接 LVGL 时，这里改成通知 lv_disp_flush_ready。
 */
static bool on_color_trans_done(esp_lcd_panel_io_handle_t io,
                                esp_lcd_panel_io_event_data_t *edata, void *ctx)
{
    BaseType_t hp = pdFALSE;                   // 是否需要在中断退出时切到更高优先级任务
    xSemaphoreGiveFromISR(s_flush_done, &hp);  // 中断安全版 give，唤醒等待刷屏完成的任务
    return hp == pdTRUE;                        // 返回 true 让 FreeRTOS 立即让出 CPU 给被唤醒任务
}

/*
 * TE(撕裂同步)中断：面板每帧扫描进入 vblank 时在 OLED_TE(IO16) 给一个脉冲。
 * 我们在每帧开始前等这个脉冲，把整屏写入对齐到 vblank，避免“写入光标”和“面板扫描”
 * 错相导致的可见撕裂(肉眼看到的移动黑条)。ISR 只 give 信号量。
 */
static void IRAM_ATTR te_isr(void *arg)
{
    BaseType_t hp = pdFALSE;
    xSemaphoreGiveFromISR(s_te_sem, &hp);
    if (hp == pdTRUE) {
        portYIELD_FROM_ISR();
    }
}

/* 配置 OLED_TE(IO16) 为上升沿中断输入并挂 ISR（面板初始化已发 0x35 使能 TE 输出）。 */
static void te_gpio_init(void)
{
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << PIN_OLED_TE),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_POSEDGE,            // TE 脉冲上升沿 = 一帧 vblank 起点
    };
    gpio_config(&io);
    gpio_isr_handler_add(PIN_OLED_TE, te_isr, NULL);  // GPIO 中断服务已在 display_co5300_init 统一安装
}

/* ---------------- 屏供电 (OLED_VBAT_EN) ---------------- */

/* 把 OLED_VBAT_EN 配成推挽输出（不带上下拉），用于控制屏 VBAT 通断 */
static void vbat_gpio_init(void)
{
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << PIN_OLED_VBAT_EN), // 只配这一个引脚（位掩码形式）
        .mode = GPIO_MODE_OUTPUT,                   // 输出模式
        .pull_up_en = GPIO_PULLUP_DISABLE,          // 关内部上拉（外部电路已定）
        .pull_down_en = GPIO_PULLDOWN_DISABLE,      // 关内部下拉
        .intr_type = GPIO_INTR_DISABLE,             // 不用中断
    };
    gpio_config(&io);                               // 应用配置
}

/* 设置屏供电：on=拉高使能（给屏上电），off=拉低（断屏电）。高有效。 */
static inline void vbat_set(bool on)
{
    gpio_set_level(PIN_OLED_VBAT_EN, on ? 1 : 0);
}

/* ---------------- panel 对象创建（开机一次） ---------------- */

/*
 * 建立 SPI 总线 + 面板 IO + CO5300 面板对象。这些对象建一次即可，
 * 断电/上电恢复时不需要重建（只需重跑 reset+init，见 panel_power_up）。
 */
static esp_err_t lcd_create_objects(void)
{
    // 用官方宏填 QSPI 总线配置：4 根数据线 + 时钟 + 单次最大传输字节数（够一整帧）
    spi_bus_config_t buscfg = CO5300_PANEL_BUS_QSPI_CONFIG(
        PIN_OLED_CLK, PIN_OLED_IO0, PIN_OLED_IO1, PIN_OLED_IO2, PIN_OLED_IO3,
        LCD_H_RES * LCD_V_RES * LCD_BIT_PER_PIXEL / 8);   // max_transfer_sz = 一帧字节数
    esp_err_t ret = spi_bus_initialize(LCD_HOST, &buscfg, SPI_DMA_CH_AUTO);  // 初始化总线，DMA 通道自动选
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "spi_bus_initialize failed: %s", esp_err_to_name(ret));
        return ret;                                        // 总线起不来直接返回
    }

    // 创建面板 IO（命令/像素的搬运层）
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_io_spi_config_t io_config =
        CO5300_PANEL_IO_QSPI_CONFIG(PIN_OLED_CS, on_color_trans_done, NULL);  // CS 引脚 + 刷屏完成回调
    io_config.pclk_hz = LCD_PCLK_HZ;                       // 覆盖宏里默认的 40MHz，拉满到 80MHz
    ret = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &io_config, &io);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "new_panel_io_spi failed: %s", esp_err_to_name(ret));
        return ret;
    }

    // 厂商配置：告诉驱动走 QSPI 接口（而非普通 SPI），命令/像素前缀按 0x02/0x32 封包
    co5300_vendor_config_t vendor_config = {
        .flags = { .use_qspi_interface = 1 },
    };
    // 面板设备配置：复位脚、RGB 颜色顺序、像素位宽、挂上厂商配置
    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = PIN_OLED_RST,                    // 复位脚交给驱动管（reset 时自动发脉冲）
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,        // 子像素顺序 RGB
        .bits_per_pixel = LCD_BIT_PER_PIXEL,               // 16bit → 驱动内部 COLMOD=0x55
        .vendor_config = &vendor_config,
    };
    ret = esp_lcd_new_panel_co5300(io, &panel_config, &s_panel);  // 创建 CO5300 面板对象
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "new_panel_co5300 failed: %s", esp_err_to_name(ret));
    }
    return ret;
}

/*
 * 上电点屏：给屏供电 → 硬复位 → 重跑厂商初始化序列 → 点亮 → 设亮度。
 * 注意：断屏电后面板内部寄存器全部丢失，所以每次重新上电都必须走完整 init，
 * 不能只拉个电平就指望它亮。
 */
static void panel_power_up(void)
{
    vbat_set(true);                                  // 1) 拉高 OLED_VBAT_EN，给屏 VBAT 上电
    vTaskDelay(pdMS_TO_TICKS(20));                   // 2) 等供电稳定（电容充电）
    esp_lcd_panel_reset(s_panel);                    // 3) 硬复位：驱动按时序拉 RST 低再高
    esp_lcd_panel_init(s_panel);                     // 4) 下发 MADCTL/COLMOD + 厂商初始化命令序列
    // 5) 列偏移：CO5300 这块屏可见区从第 6 列开始(可见 6..471)。不设的话 draw_bitmap 按 0..465 写，
    //    最右一条 6px 竖条永远写不到 → 残留上电颜色不变。设 x_gap=6 让绘制对齐可见区。
    esp_lcd_panel_set_gap(s_panel, LCD_COL_OFFSET, 0);
    esp_lcd_panel_disp_on_off(s_panel, true);        // 6) 发 DISPON(0x29) 点亮显示
    esp_lcd_panel_co5300_set_brightness(s_panel, s_brightness);  // 7) 恢复亮度（0x51）
    s_screen_on = true;                              // 8) 标记屏已点亮（供其它函数/任务判断）
}

/* ---------------- 对外：电源 / 背光 ---------------- */

/*
 * 屏幕电源开关（低功耗核心接口）。
 *   on=true : 给屏上电 + 重新初始化点屏。
 *   on=false: 关显示 + 拉低 VBAT 断屏电（最省电；触摸芯片另有 VCI 常供电，仍能唤醒）。
 */
void display_co5300_screen_power(bool on)
{
    if (!s_panel) {                                  // 还没 init 过（面板对象未建），直接忽略
        ESP_LOGW(TAG, "screen_power before init, ignore");
        return;
    }
    if (on == s_screen_on) {                         // 状态没变化，幂等返回，避免重复 init/断电
        return;
    }
    if (on) {
        panel_power_up();                            // 上电 + 复位 + 初始化 + 点亮
        ESP_LOGI(TAG, "screen power ON");
    } else {
        s_screen_on = false;                         // 先清标志，挡住 demo 任务别再往断电的屏上刷
        vTaskDelay(pdMS_TO_TICKS(10));               // 给正在进行的一帧一点收尾时间
        esp_lcd_panel_disp_on_off(s_panel, false);   // 发 DISPOFF(0x28) 关显示
        vbat_set(false);                             // 拉低 OLED_VBAT_EN，切断屏 VBAT
        ESP_LOGI(TAG, "screen power OFF (VBAT cut)");
    }
}

/* 设置亮度百分比 0..100（CO5300 的 0x51 命令）。会记忆到 s_brightness，断电恢复后沿用。 */
void display_co5300_set_brightness(uint8_t percent)
{
    if (percent > 100) percent = 100;               // 限幅，防越界
    s_brightness = percent;                          // 记忆当前值
    if (s_panel && s_screen_on) {                    // 仅在屏已点亮时才真正下发命令
        esp_lcd_panel_co5300_set_brightness(s_panel, percent);
    }
}

/*
 * 背光开关。AMOLED 自发光、无独立背光，这里等价于亮度命令：
 *   on  → 恢复到记忆亮度（若记忆为 0 则给 100 保证可见）
 *   off → 亮度 0（屏黑但仍上电，区别于 screen_power 的彻底断电）
 */
void display_co5300_backlight(bool on)
{
    if (s_panel && s_screen_on) {
        esp_lcd_panel_co5300_set_brightness(s_panel, on ? (s_brightness ? s_brightness : 100) : 0);
    }
}

/* 查询屏当前是否上电点亮 */
bool display_co5300_is_on(void)
{
    return s_screen_on;
}

/* ---------------- 变色 demo 任务 ---------------- */

/*
 * 色相(hue)→RGB565。h 取 0..1535(6 段 ×256)，S=V=最大，输出整条彩虹。
 * 直接走 565 数值递增会因绿色占中间 6 位而颜色错乱，按色相扫才能像调色板一样顺滑过所有颜色。
 */
static uint16_t hue_to_rgb565(uint16_t h)
{
    uint8_t seg = h >> 8;            // 第几段 0..5
    uint8_t f   = h & 0xFF;          // 段内插值 0..255
    uint8_t r, g, b;
    switch (seg) {
        case 0:  r = 255;     g = f;       b = 0;       break;  // 红→黄
        case 1:  r = 255 - f; g = 255;     b = 0;       break;  // 黄→绿
        case 2:  r = 0;       g = 255;     b = f;       break;  // 绿→青
        case 3:  r = 0;       g = 255 - f; b = 255;     break;  // 青→蓝
        case 4:  r = f;       g = 0;       b = 255;     break;  // 蓝→品红
        default: r = 255;     g = 0;       b = 255 - f; break;  // 品红→红
    }
    // RGB888 → RGB565：R 取高 5 位、G 取高 6 位、B 取高 5 位
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

/*
 * bring-up 演示任务：整屏按【色相环】平滑扫过整条彩虹并循环，像调色板一样顺滑。
 *
 * 关于缓冲：esp_lcd 的 SPI/QSPI 通道不会给事务带 SPI_TRANS_DMA_USE_PSRAM 标志，
 * 因此送给 draw_bitmap 的缓冲必须是【内部 DMA 内存】；若放 PSRAM，SPI master 会把整块
 * 拷到内部 RAM 中转(434KB)而失败(setup_dma_priv_buffer / priv TX buffer OOM)。
 * 整帧 434KB 内部放不下，故改用“一条横带”的小缓冲分多带刷满全屏——总字节数不变，
 * QSPI 带宽是瓶颈，刷新率不受影响。(PSRAM 留给后续 LVGL 的渲染缓冲，那条路另行处理。)
 */
#define DEMO_BAND_LINES 24                                            // 每条横带的行数（缓冲≈466*24*2=22KB 内部RAM）
#define DEMO_HUE_STEP   2                                             // 每帧色相步进(0..1535)，越小越顺滑
static void co5300_demo_task(void *arg)
{
    const size_t band_px = (size_t)LCD_H_RES * DEMO_BAND_LINES;        // 一条带的像素数
    uint16_t *band = heap_caps_malloc(band_px * sizeof(uint16_t), MALLOC_CAP_DMA);  // 内部 DMA RAM，可直接被 SPI DMA
    if (!band) {
        ESP_LOGE(TAG, "OOM band buffer (%u bytes internal DMA)", (unsigned)(band_px * 2));
        vTaskDelete(NULL);
        return;
    }
    ESP_LOGI(TAG, "band buffer @%p %u bytes (%d lines); hue sweep @ %d MHz QSPI",
             band, (unsigned)(band_px * 2), DEMO_BAND_LINES, LCD_PCLK_HZ / 1000000);

    te_gpio_init();                                                   // 配 TE 中断，用于每帧对齐 vblank
    bool te_warned = false;

    uint16_t hue = 0;                                                 // 当前色相 0..1535
    while (1) {
        if (!s_screen_on) {                                           // 屏被断电时不刷，避免与电源控制打架
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        // 等 TE(vblank) 再开始整屏写入，消除撕裂(移动黑条)。50ms 超时兜底：若 TE 没接好也能自由刷。
        if (xSemaphoreTake(s_te_sem, pdMS_TO_TICKS(50)) != pdTRUE && !te_warned) {
            ESP_LOGW(TAG, "TE(IO16) no pulse, free-running (画面可能有撕裂)");
            te_warned = true;
        }

        uint16_t c = hue_to_rgb565(hue);                             // 色相→565
        // 面板要求高字节在前(MSB first)，而内存里 uint16 是小端，故把高低字节交换后再填
        uint16_t v = (uint16_t)((c << 8) | (c >> 8));
        for (size_t i = 0; i < band_px; i++) {                        // 整条带填同一个颜色（纯色屏，整帧同色可复用）
            band[i] = v;
        }
        // 紧接 TE 之后把所有横带连续排队下发（不逐带阻塞），尽快刷完一整帧，把写入压在 vblank 附近。
        int nbands = 0;
        for (int y = 0; y < LCD_V_RES; y += DEMO_BAND_LINES) {
            int lines = (y + DEMO_BAND_LINES <= LCD_V_RES) ? DEMO_BAND_LINES : (LCD_V_RES - y);
            esp_lcd_panel_draw_bitmap(s_panel, 0, y, LCD_H_RES, y + lines, band);
            nbands++;
        }
        // 整帧排队后再统一等所有带的 DMA 完成（计数信号量），之后才允许下一帧复用 band 缓冲
        for (int i = 0; i < nbands; i++) {
            xSemaphoreTake(s_flush_done, pdMS_TO_TICKS(200));
        }

        hue += DEMO_HUE_STEP;                                         // 色相步进
        if (hue >= 1536) {                                           // 转完一圈回绕
            hue -= 1536;
        }
        // 不再用固定 vTaskDelay：由 TE 把帧率锁到面板刷新率，转色速度靠 DEMO_HUE_STEP 调。
    }
}

/* ---------------- 触摸（CHSC6417）最小 bring-up ---------------- */

/* 初始化触摸 I2C（legacy 驱动）。 */
static esp_err_t touch_i2c_init(void)
{
    i2c_config_t conf = {
        .mode = I2C_MODE_MASTER,
        .sda_io_num = PIN_TP_SDA,
        .scl_io_num = PIN_TP_SCL,
        .sda_pullup_en = GPIO_PULLUP_ENABLE,
        .scl_pullup_en = GPIO_PULLUP_ENABLE,
        .master.clk_speed = TP_I2C_HZ,
    };
    esp_err_t ret = i2c_param_config(s_tp_port, &conf);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "i2c_param_config failed: %s", esp_err_to_name(ret));
        return ret;
    }
    ret = i2c_driver_install(s_tp_port, I2C_MODE_MASTER, 0, 0, 0);  // master 无需收发缓冲
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "i2c_driver_install failed: %s", esp_err_to_name(ret));
    }
    return ret;
}

/* 触摸芯片硬复位：拉低保持 → 抬高 → 等够时间它才开始上报第一个点 */
static void touch_reset(void)
{
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << PIN_TP_RST),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);                              // 复位脚配成输出
    gpio_set_level(PIN_TP_RST, 0);                 // 拉低复位
    vTaskDelay(pdMS_TO_TICKS(20));                 // 保持 >=10ms（规格要求）
    gpio_set_level(PIN_TP_RST, 1);                 // 抬高释放复位
    vTaskDelay(pdMS_TO_TICKS(200));                // 等 >=200ms，IC 内部就绪后才会上报
}

/*
 * TP_INT(IO2) 中断服务程序。运行在中断上下文，铁律是“快进快出、不碰阻塞 API”，
 * 所以这里绝不在 ISR 里读 I2C（I2C 是阻塞的），只发一个任务通知，把真正的读
 * 交给触摸任务去做。
 */
static void IRAM_ATTR touch_int_isr(void *arg)
{
    BaseType_t hp = pdFALSE;                       // 是否有更高优先级任务被唤醒
    vTaskNotifyGiveFromISR(s_touch_task, &hp);     // 通知触摸任务“有触摸事件，去读一下”
    if (hp == pdTRUE) {                            // 若唤醒的任务优先级更高
        portYIELD_FROM_ISR();                      // 中断退出时立即切过去，降低响应延迟
    }
}

/* 把 TP_INT(IO2) 配成下降沿中断输入并挂上 ISR。空闲高、触摸时被芯片拉低 → 下降沿。 */
static void touch_int_init(void)
{
    // 若上次睡前把 IO2 锁在了 RTC 域（hold 跨 deep-sleep 保持），先释放交还数字 GPIO，
    // 否则下面的 gpio_config 不生效。冷启动时这两步对未进 RTC 域的脚是无害空操作。
    rtc_gpio_hold_dis(PIN_TP_INT);
    rtc_gpio_deinit(PIN_TP_INT);

    gpio_config_t io = {
        .pin_bit_mask = (1ULL << PIN_TP_INT),
        .mode = GPIO_MODE_INPUT,                   // 输入：读芯片的中断信号
        .pull_up_en = GPIO_PULLUP_ENABLE,          // 上拉保证空闲为高（板上另有外部 10k 上拉）
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_NEGEDGE,            // 下降沿触发 = 有触摸/数据就绪
    };
    gpio_config(&io);

    // GPIO 中断服务已在 display_co5300_init 统一安装，这里只挂本脚的处理函数
    gpio_isr_handler_add(PIN_TP_INT, touch_int_isr, NULL);  // 给 IO2 挂上面那个 ISR
}

/* 触摸触发进入深度睡眠：先等 IO2 回高(手指松开/INT 空闲)，再睡，否则 ext1 低电平唤醒会立刻自触发。 */
static void touch_enter_sleep(void)
{
    extern void enter_deep_sleep(void);            // main.c：关US673+关屏断电+IO2配ext1唤醒+进深睡
    ESP_LOGI(TAG, "touch -> deep sleep (touch again to wake)");
    for (int i = 0; i < 100 && gpio_get_level(PIN_TP_INT) == 0; i++) {
        vTaskDelay(pdMS_TO_TICKS(5));              // 等 IO2 抬回高，最多 500ms
    }
    enter_deep_sleep();                            // 不返回(整机进深睡，触摸 IO2 拉低才唤醒复位)
}

/*
 * INT 触发后读一帧触摸。检测"一次完整点击"(按下→抬手)：
 *   抬手时若已解锁 → 进深睡；否则(触摸唤醒后的第一下)只解锁，下一下才睡。
 * CHSC6417 单点帧：buf[0]低2位=点数, bit6/7=X/Y高位, buf[1]/[2]=X/Y低8位。
 */
static void touch_read_and_report(void)
{
    uint8_t buf[3] = {0};
    if (i2c_master_read_from_device(s_tp_port, TP_I2C_ADDR, buf, sizeof(buf), pdMS_TO_TICKS(50)) != ESP_OK) {
        return;                                    // 偶发读失败忽略，等下一次 INT
    }
    uint8_t num = buf[0] & 0x03;
    if (num) {                                     // 按下
        if (!s_tp_pressed) {                       // 按下沿：打印一次坐标
            uint16_t x = (uint16_t)(((buf[0] & 0x40) >> 6) << 8) | buf[1];
            uint16_t y = (uint16_t)(((buf[0] & 0x80) >> 7) << 8) | buf[2];
            ESP_LOGI(TAG, "touch X:%u Y:%u", x, y);
        }
        s_tp_pressed = true;
        return;
    }
    // num==0：抬手。若构成一次完整点击则按规则处理
    if (s_tp_pressed) {
        s_tp_pressed = false;
        if (s_tp_sleep_armed) {
            touch_enter_sleep();                   // 摸一下 → 睡(不返回)
        } else {
            s_tp_sleep_armed = true;               // 唤醒后的这一下只解锁，下一下才睡
            ESP_LOGI(TAG, "touch armed: next tap will sleep");
        }
    }
}

/*
 * 触摸任务（中断驱动）：装 I2C → 复位芯片 → 配 IO2 下降沿中断，之后平时阻塞在通知上不占 CPU。
 * 每当 INT 下降沿(数据就绪)，ISR 唤醒它【立刻】读一帧——点数据只在 INT 拉低那刻有效，
 * INT 回高后寄存器清 0(轮询会读到 num=0)。
 */
static void touch_task(void *arg)
{
    s_touch_task = xTaskGetCurrentTaskHandle();    // 先拿到自己的句柄，供 ISR notify（避免与 ISR 安装竞态）

    if (touch_i2c_init() != ESP_OK) {              // 1) 装 legacy I2C 驱动
        vTaskDelete(NULL);
        return;
    }
    touch_reset();                                 // 2) 复位触摸芯片
    touch_int_init();                              // 3) 配 IO2 下降沿中断 + 挂 ISR

    // "摸一下睡/再摸一下醒"：冷启动首次点击即可睡；若本次是触摸(EXT1)唤醒来的，
    // 唤醒的那一下不能立刻又睡，故先不解锁(等那一下抬手后才 armed)。
    s_tp_sleep_armed = (esp_sleep_get_wakeup_cause() != ESP_SLEEP_WAKEUP_EXT1);
    ESP_LOGI(TAG, "touch ready (tap to sleep%s)", s_tp_sleep_armed ? "" : " after release");

    while (1) {
        // 阻塞等 TP_INT 下降沿（ISR 里 notify）；不轮询、不占 CPU
        if (ulTaskNotifyTake(pdTRUE, portMAX_DELAY)) {
            touch_read_and_report();               // 被唤醒 → 立刻读一帧
        }
    }
}

/* ---------------- 对外：触摸 INT(IO2) 一脚两用（中断 / 唤醒） ---------------- */

/*
 * 睡前：把 IO2 从运行时的“数字下降沿中断”切成 deep-sleep 的“ext1 低电平唤醒源”。
 * 触摸 INT 空闲高、有触摸时被芯片拉低，故用 ANY_LOW 唤醒。本函数不进入睡眠。
 */
void display_co5300_touch_set_wakeup(void)
{
    gpio_isr_handler_remove(PIN_TP_INT);   // 摘掉运行时的数字 GPIO 中断处理
    gpio_intr_disable(PIN_TP_INT);         // 关掉该脚的 GPIO 中断

    // 把 IO2 交给 RTC 控制器：输入 + 上拉(空闲高) + 关下拉，睡眠期间由它监测低电平
    rtc_gpio_init(PIN_TP_INT);
    rtc_gpio_set_direction(PIN_TP_INT, RTC_GPIO_MODE_INPUT_ONLY);
    rtc_gpio_pullup_en(PIN_TP_INT);
    rtc_gpio_pulldown_dis(PIN_TP_INT);

    esp_sleep_enable_ext1_wakeup(1ULL << PIN_TP_INT, ESP_EXT1_WAKEUP_ANY_LOW);  // 低电平唤醒
    rtc_gpio_hold_en(PIN_TP_INT);          // 锁定，保证睡眠期间电平/上拉不丢（hold 跨 deep-sleep 保持）

    ESP_LOGI(TAG, "touch IO2 -> deep-sleep wakeup (ext1 any-low)");
}

/*
 * 醒后：把 IO2 切回运行时的“下降沿外部中断脚”。
 * touch_int_init 内部会先释放 RTC hold/deinit 再重配中断，故 deep-sleep 唤醒(整机复位)
 * 走 init、light-sleep 唤醒手动调本函数，都能正确恢复。
 */
void display_co5300_touch_set_interrupt(void)
{
    touch_int_init();
    ESP_LOGI(TAG, "touch IO2 -> runtime interrupt (negedge)");
}

/* ---------------- 对外入口 ---------------- */

/*
 * 开机一把初始化：配 VBAT 脚 → 建刷屏信号量 → 建面板对象 → 上电点屏 →
 * 起“变色 demo”和“触摸（中断驱动）”两个任务。
 * 深睡唤醒后 ESP32 整机复位、app_main 重跑，会再次走到这里把屏点起来。
 */
void display_co5300_init(void)
{
    vbat_gpio_init();                              // 先把 VBAT 使能脚配成输出（默认低，由 power_up 拉高）

    // 刷屏完成用计数信号量（一帧多带、整帧排队后统一 take）；TE 用二值信号量（每帧一个脉冲）
    s_flush_done = xSemaphoreCreateCounting(32, 0);
    s_te_sem = xSemaphoreCreateBinary();
    if (!s_flush_done || !s_te_sem) {
        ESP_LOGE(TAG, "create sem failed");
        return;
    }

    if (lcd_create_objects() != ESP_OK) {          // 建 SPI 总线 + panel_io + 面板对象
        ESP_LOGE(TAG, "lcd create objects failed, skip display");
        return;                                    // 屏起不来就不继续（不影响主业务）
    }
    panel_power_up();                              // 上电点屏（深睡唤醒重启后也会走到这里）

    // 统一安装 GPIO 中断服务一次（TE 与 触摸INT 共用；之后各自只 gpio_isr_handler_add）
    esp_err_t r = gpio_install_isr_service(0);
    if (r != ESP_OK && r != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "gpio_install_isr_service failed: %s", esp_err_to_name(r));
    }

    // 起两个独立任务：一个刷屏变色，一个中断驱动的触摸读取（平时阻塞、来中断才读）。
    xTaskCreate(co5300_demo_task, "co5300_demo", 4 * 1024, NULL, 4, NULL);
    xTaskCreate(touch_task, "tp_int", 4 * 1024, NULL, 5, NULL);
}
