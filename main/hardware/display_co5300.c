/**
 * display_co5300.c — CO5300 QSPI AMOLED + CHSC6417 触摸 板级集成（ZYXM2604-01）。
 * 显示走 esp_lcd_co5300(QSPI panel_io + DMA) 交 LVGL(lvgl_app); 触摸走 i2c_master 中断读取。
 *
 * 引脚（原理图 SCH_ZYXM2604-01VS1.0）：
 *   显示 QSPI:  CLK=IO13 IO0=IO14 IO1=IO21 IO2=IO47 IO3=IO48  CS=IO6 RST=IO5 TE=IO16
 *   屏供电:     OLED_VBAT_EN=IO41（高有效）；主板 DCDC_5V_EN=IO8 在 app_main 拉高
 *   触摸 I2C:   SCL=IO1 SDA=IO4 INT=IO2 RST=IO42  从机 0x2E(7bit)
 */

#include "display_co5300.h"
#include "lvgl_app.h"
#include "dev_info.h"                 // get_info_by_key / JOYINSIDE_KV_DEV_VOL(UI 读音量)
#include "joyinside_err.h"            // JOYINSIDE_OK

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "driver/i2c_master.h"        // 新版 I2C master 驱动（触摸）
#include "driver/rtc_io.h"            // 睡眠时 IO2 切 RTC 唤醒源
#include "esp_sleep.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_co5300.h"
#include "esp_log.h"

static const char *TAG = "co5300";

/* ---------------- 引脚 ---------------- */
#define PIN_OLED_CLK     GPIO_NUM_13
#define PIN_OLED_IO0     GPIO_NUM_14
#define PIN_OLED_IO1     GPIO_NUM_21
#define PIN_OLED_IO2     GPIO_NUM_47
#define PIN_OLED_IO3     GPIO_NUM_48
#define PIN_OLED_CS      GPIO_NUM_6
#define PIN_OLED_RST     GPIO_NUM_5
#define PIN_OLED_TE      GPIO_NUM_16   // 撕裂同步(本工程暂未用)
#define PIN_OLED_VBAT_EN GPIO_NUM_41

#define PIN_TP_SCL       GPIO_NUM_1
#define PIN_TP_SDA       GPIO_NUM_4
#define PIN_TP_INT       GPIO_NUM_2
#define PIN_TP_RST       GPIO_NUM_42

#define LCD_HOST         SPI2_HOST
#define LCD_H_RES        466
#define LCD_V_RES        466
#define LCD_COL_OFFSET   6            // 可见区列起始(可见列 6..471)
#define LCD_BIT_PER_PIXEL 16          // RGB565
#define LCD_PCLK_HZ      (80 * 1000 * 1000)  // QSPI 80MHz（不稳可降 60/40）

#define TP_I2C_PORT      I2C_NUM_0
#define TP_I2C_ADDR      0x2E         // 0x5c(8bit)>>1
#define TP_I2C_HZ        (100 * 1000) // 100kHz（CHSC 读数据会拉时钟，400k 易超时）

// 触摸低功耗双击手势: 硬复位后写寄存器 0xD001 使能(0xD000=关), 之后仅双击上报, buf[0]==0xFD 即双击唤醒。
#define TP_REG_GESTURE_EN     0xD001
#define TP_GESTURE_DOUBLE_TAP 0xFD

// ===== 低功耗电流测试开关 =====
// 置 1: 正常运行时单击屏幕即进入深睡(双击唤醒)，方便硬件测睡眠电流。发布前置 0。
#define TOUCH_TAP_TO_SLEEP_TEST  0

static esp_lcd_panel_handle_t s_panel;
static esp_lcd_panel_io_handle_t s_io;        // 保存 io 句柄供 LVGL 注册刷屏完成回调
static i2c_master_bus_handle_t s_tp_bus;
static i2c_master_dev_handle_t s_tp_dev;
static TaskHandle_t s_touch_task;
static volatile int16_t s_tp_x, s_tp_y;       // 最近触摸坐标(供 LVGL indev 读)
static volatile bool s_tp_pressed;            // 当前是否按下
static volatile bool s_tp_gesture;            // 触摸处于双击手势低功耗模式(熄屏/深睡前置)
static bool s_screen_on;
static uint8_t s_brightness = 100;

/* ---------------- 屏供电 (OLED_VBAT_EN) ---------------- */

static void vbat_gpio_init(void)
{
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << PIN_OLED_VBAT_EN),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);
}

static inline void vbat_set(bool on) { gpio_set_level(PIN_OLED_VBAT_EN, on ? 1 : 0); }

// CO5300 QSPI 裸命令(opcode 0x02<<24 | cmd<<8): 掉电前发 Sleep In 用。
#define LCD_CMD_SLPIN  0x10   // Sleep In: 控制器进最低功耗
static void panel_send_cmd(uint8_t cmd)
{
    if (s_io) esp_lcd_panel_io_tx_param(s_io, ((uint32_t)0x02 << 24) | ((uint32_t)cmd << 8), NULL, 0);
}

/* ---------------- 面板对象创建（开机一次） ---------------- */

static esp_err_t lcd_create_objects(void)
{
    spi_bus_config_t buscfg = CO5300_PANEL_BUS_QSPI_CONFIG(
        PIN_OLED_CLK, PIN_OLED_IO0, PIN_OLED_IO1, PIN_OLED_IO2, PIN_OLED_IO3,
        LCD_H_RES * 80 * LCD_BIT_PER_PIXEL / 8);   // 单次最多 80 行像素(内部局部缓冲,无 PSRAM bounce)
    esp_err_t ret = spi_bus_initialize(LCD_HOST, &buscfg, SPI_DMA_CH_AUTO);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "spi_bus_initialize failed: %s", esp_err_to_name(ret));
        return ret;
    }

    esp_lcd_panel_io_spi_config_t io_config =
        CO5300_PANEL_IO_QSPI_CONFIG(PIN_OLED_CS, NULL, NULL);  // 刷屏完成回调由 LVGL 注册
    io_config.pclk_hz = LCD_PCLK_HZ;
    ret = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &io_config, &s_io);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "new_panel_io_spi failed: %s", esp_err_to_name(ret));
        return ret;
    }

    co5300_vendor_config_t vendor_config = { .flags = { .use_qspi_interface = 1 } };
    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = PIN_OLED_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = LCD_BIT_PER_PIXEL,
        .vendor_config = &vendor_config,
    };
    ret = esp_lcd_new_panel_co5300(s_io, &panel_config, &s_panel);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "new_panel_co5300 failed: %s", esp_err_to_name(ret));
    }
    return ret;
}

/* 上电点屏：供电 → 硬复位 → 重跑 init → 列偏移 → 点亮 → 设亮度（断电恢复也走这条）。
 * defer_backlight=true(唤醒路径): 先把亮度压 0 点屏, 盖住上电后 GRAM 随机内容(否则闪绿屏);
 * 等 LVGL 整屏重绘完由 on_lvgl_first_frame 回调恢复亮度。开机路径传 false, 立即恢复亮度。 */
static void panel_power_up(bool defer_backlight)
{
    gpio_hold_dis(PIN_OLED_VBAT_EN);   // 释放深睡/熄屏对 IO41 的电平锁存, 否则 vbat_set(true) 不生效
    vbat_set(true);
    vTaskDelay(pdMS_TO_TICKS(20));
    esp_lcd_panel_reset(s_panel);
    esp_lcd_panel_init(s_panel);
    esp_lcd_panel_set_gap(s_panel, LCD_COL_OFFSET, 0);   // 可见区列偏移 6
    esp_lcd_panel_disp_on_off(s_panel, true);
    esp_lcd_panel_co5300_set_brightness(s_panel, defer_backlight ? 0 : s_brightness);
    s_screen_on = true;
    lvgl_app_set_panel_ready(true);          // 面板就绪, 放行 flush 推屏
}

/* LVGL 唤醒后整屏重绘完成回调: 此刻正确画面已在 GRAM, 恢复亮度(消唤醒绿屏)。注册见 display_co5300_init。 */
static void on_lvgl_first_frame(void)
{
    if (s_panel && s_screen_on)
        esp_lcd_panel_co5300_set_brightness(s_panel, s_brightness);
}

/* ---------------- 对外：电源 / 背光 ---------------- */

void display_co5300_screen_power(bool on)
{
    if (!s_panel) return;
    if (on == s_screen_on) return;
    if (on) {
        panel_power_up(true);               // 唤醒: 亮度0点屏防绿屏, 待 LVGL 重绘完回调恢复亮度
        ESP_LOGI(TAG, "screen power ON");
    } else {
        lvgl_app_set_panel_ready(false);      // 先挡住 flush 再断电: 免与推屏/DMA 并发访问面板
        s_screen_on = false;
        esp_lcd_panel_disp_on_off(s_panel, false);   // 0x28 Display Off
        panel_send_cmd(LCD_CMD_SLPIN);               // 0x10 Sleep In: 控制器进最低功耗
        vTaskDelay(pdMS_TO_TICKS(20));               // 等 Sleep In 生效
        vbat_set(false);                             // 断 OLED_VBAT
        gpio_hold_en(PIN_OLED_VBAT_EN);              // 锁存 IO41 低: 深睡期间不失锁重新供电
        ESP_LOGI(TAG, "screen power OFF (SLPIN + VBAT cut + hold)");
    }
}

void display_co5300_set_brightness(uint8_t percent)
{
    if (percent > 100) percent = 100;
    s_brightness = percent;
    if (s_panel && s_screen_on) esp_lcd_panel_co5300_set_brightness(s_panel, percent);
}

void display_co5300_backlight(bool on)
{
    if (s_panel && s_screen_on)
        esp_lcd_panel_co5300_set_brightness(s_panel, on ? (s_brightness ? s_brightness : 100) : 0);
}

bool display_co5300_is_on(void) { return s_screen_on; }

/* 熄屏(低功耗但不深睡): 关显示+断 VBAT, 触摸进双击手势模式。双击由触摸任务自动亮屏+恢复(见 touch_read_and_report)。 */
static void touch_enter_gesture(void);   // 前向声明
void display_co5300_screen_off(void)
{
    display_co5300_screen_power(false);   // 关显示 + 拉低 OLED_VBAT_EN 断屏电
    touch_enter_gesture();                // 触摸进双击手势低功耗(双击 0xFD 唤醒)
}

/* ---------------- 触摸（CHSC6417, legacy I2C, 中断驱动） ---------------- */

static esp_err_t touch_i2c_init(void)
{
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = TP_I2C_PORT,
        .sda_io_num = PIN_TP_SDA,
        .scl_io_num = PIN_TP_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    esp_err_t ret = i2c_new_master_bus(&bus_cfg, &s_tp_bus);
    if (ret != ESP_OK) { ESP_LOGE(TAG, "i2c_new_master_bus: %s", esp_err_to_name(ret)); return ret; }

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = TP_I2C_ADDR,
        .scl_speed_hz = TP_I2C_HZ,
    };
    ret = i2c_master_bus_add_device(s_tp_bus, &dev_cfg, &s_tp_dev);
    if (ret != ESP_OK) ESP_LOGE(TAG, "i2c_master_bus_add_device: %s", esp_err_to_name(ret));
    return ret;
}

static void touch_reset(void)
{
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << PIN_TP_RST),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);
    gpio_set_level(PIN_TP_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(PIN_TP_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(200));
}

/* TP_INT 中断：只通知任务，不在 ISR 碰 I2C */
static void IRAM_ATTR touch_int_isr(void *arg)
{
    BaseType_t hp = pdFALSE;
    vTaskNotifyGiveFromISR(s_touch_task, &hp);
    if (hp == pdTRUE) portYIELD_FROM_ISR();
}

/* 把 IO2 配成下降沿中断输入（先释放可能的 RTC hold，深睡唤醒后才能用作数字 GPIO）。 */
static void touch_int_init(void)
{
    rtc_gpio_hold_dis(PIN_TP_INT);
    rtc_gpio_deinit(PIN_TP_INT);
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << PIN_TP_INT),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_NEGEDGE,
    };
    gpio_config(&io);
    gpio_isr_handler_add(PIN_TP_INT, touch_int_isr, NULL);  // GPIO 中断服务已在 init 统一安装
}

/* 写触摸 16bit 寄存器(MSB 在前, 无数据), 用于进双击手势模式。须在任务上下文调用。 */
static esp_err_t touch_write_reg16(uint16_t reg)
{
    uint8_t a[2] = { (uint8_t)(reg >> 8), (uint8_t)reg };
    return i2c_master_transmit(s_tp_dev, a, sizeof(a), 50);
}

/* 触摸进双击手势低功耗: 硬复位 + 写 0xD001。之后仅双击上报(buf[0]=0xFD)。 */
static void touch_enter_gesture(void)
{
    s_tp_gesture = true;                     // 先置位: 并发的读走手势分支(良性)
    s_tp_pressed = false;                    // 清按下态: 免灭屏期 indev 持续喂 pressed
    touch_reset();                           // 硬复位
    esp_err_t r = touch_write_reg16(TP_REG_GESTURE_EN);
    if (r != ESP_OK) ESP_LOGW(TAG, "touch enter gesture(0xD001) failed: %s", esp_err_to_name(r));
    else             ESP_LOGI(TAG, "touch -> gesture(double-tap) low-power");
}

/* 触摸退出手势恢复正常上报: 硬复位即恢复。 */
static void touch_exit_gesture(void)
{
    s_tp_gesture = false;
    s_tp_pressed = false;
    touch_reset();
    ESP_LOGI(TAG, "touch -> normal (resume)");
}

/* main.c 浅待机钩子: 断WS+停书+关US673+关屏(保WiFi) / 双击唤醒开US673+重连WS。 */
extern void app_enter_standby(void);
extern void app_exit_standby(void);

/* INT 触发后读一帧:更新触摸状态(供 LVGL),并在按下沿打印坐标。CHSC6417 单点帧:buf[0]低2位=点数, bit6/7=X/Y高位, buf[1]/[2]=X/Y低8位。 */
static void touch_read_and_report(void)
{
    uint8_t buf[3] = {0};
    if (i2c_master_receive(s_tp_dev, buf, sizeof(buf), 50) != ESP_OK)   // 纯读3字节, 超时50ms
        return;

    if (s_tp_gesture) {                         // 双击手势低功耗模式: 只认双击唤醒
        if (buf[0] == TP_GESTURE_DOUBLE_TAP) {
            ESP_LOGI(TAG, "gesture: double-tap -> wake screen");
            touch_exit_gesture();               // 触摸恢复正常上报
            display_co5300_screen_power(true);  // 亮屏(重新上电点屏)
            lvgl_app_request_refresh();         // 断过 VBAT, GRAM 已丢, 请求 LVGL 整屏重绘
            app_exit_standby();                 // 开 US673 + 重连对话云 WS
        }
        return;
    }

    uint8_t num = buf[0] & 0x03;
    if (num) {
        uint16_t x = (uint16_t)(((buf[0] & 0x40) >> 6) << 8) | buf[1];
        uint16_t y = (uint16_t)(((buf[0] & 0x80) >> 7) << 8) | buf[2];
        s_tp_x = (int16_t)x;                    // 更新供 LVGL indev 读取
        s_tp_y = (int16_t)y;
        if (!s_tp_pressed) {                    // 按下沿打印一次坐标
            ESP_LOGI(TAG, "touch X:%u Y:%u", x, y);
#if TOUCH_TAP_TO_SLEEP_TEST
            ESP_LOGW(TAG, "[TEST] tap -> enter deep sleep (double-tap to wake)");
            extern void enter_deep_sleep(void);   // main.c: 关US673+关屏+触摸双击手势+ext1+深睡(不返回)
            enter_deep_sleep();
#endif
        }
        s_tp_pressed = true;
    } else {
        s_tp_pressed = false;                   // 抬手
    }
}

/* 取最近触摸点(LVGL indev read_cb 用):总写回最后坐标,返回是否按下 */
bool display_co5300_touch_get_point(int16_t *x, int16_t *y)
{
    if (x) *x = s_tp_x;
    if (y) *y = s_tp_y;
    return s_tp_pressed;
}

static void touch_task(void *arg)
{
    s_touch_task = xTaskGetCurrentTaskHandle();
    if (touch_i2c_init() != ESP_OK) { vTaskDelete(NULL); return; }
    touch_reset();
    touch_int_init();
    ESP_LOGI(TAG, "touch ready (interrupt on IO2 negedge)");
    while (1) {
        if (ulTaskNotifyTake(pdTRUE, portMAX_DELAY))
            touch_read_and_report();
    }
}

/* ---------------- 低功耗：IO2 中断/唤醒切换 ---------------- */

void display_co5300_touch_set_wakeup(void)
{
    gpio_isr_handler_remove(PIN_TP_INT);
    gpio_intr_disable(PIN_TP_INT);
    rtc_gpio_init(PIN_TP_INT);
    rtc_gpio_set_direction(PIN_TP_INT, RTC_GPIO_MODE_INPUT_ONLY);
    rtc_gpio_pullup_en(PIN_TP_INT);
    rtc_gpio_pulldown_dis(PIN_TP_INT);
    esp_sleep_enable_ext1_wakeup(1ULL << PIN_TP_INT, ESP_EXT1_WAKEUP_ANY_LOW);
    rtc_gpio_hold_en(PIN_TP_INT);
    ESP_LOGI(TAG, "touch IO2 -> deep-sleep wakeup (ext1 any-low)");
}

void display_co5300_touch_set_interrupt(void)
{
    touch_int_init();
    ESP_LOGI(TAG, "touch IO2 -> runtime interrupt (negedge)");
}

/* light sleep 的 IO2 唤醒源开关。CONFIG_PM_SLP_DISABLE_GPIO 睡时默认禁用所有 GPIO, 故必须
 * gpio_sleep_sel_dis(IO2) 让它睡中保活; GPIO 唤醒仅支持电平, 双击把 INT 拉低 → 低电平唤醒 CPU。
 * negedge ISR 仍在(light sleep 保留中断配置), 但睡时错过的下降沿不补触发 → 靠 exit_cb 补通知。 */
void display_co5300_touch_set_lightsleep_wakeup(bool en)
{
    if (en) {
        gpio_sleep_sel_dis(PIN_TP_INT);                        // IO2 睡时不被禁用(否则唤不醒)
        gpio_wakeup_enable(PIN_TP_INT, GPIO_INTR_LOW_LEVEL);   // 双击拉低 → 唤醒
        esp_sleep_enable_gpio_wakeup();
        ESP_LOGI(TAG, "touch IO2 -> light-sleep wakeup (gpio low level)");
    } else {
        gpio_wakeup_disable(PIN_TP_INT);
        gpio_sleep_sel_en(PIN_TP_INT);                         // 恢复默认(睡时禁用省电)
    }
}

/* 供 light sleep exit 回调补发: 唤醒后 IO2 仍为低, touch 任务醒来读到 0xFD 双击帧走既有唤醒链。
 * 非阻塞, IDLE 上下文安全。 */
void display_co5300_touch_notify_wake(void)
{
    if (s_touch_task) xTaskNotifyGive(s_touch_task);
}

/* ---------------- 对外入口 ---------------- */

/* UI 业务钩子:注入给 lvgl_port,使其不直接依赖 main。音量走 main 的 KV+US673,sleep 走 main 的浅待机。 */
extern void joyinside_set_vol(int vol);      // main.c: 存 KV(掉电不丢) + 下发 US673

static void ui_set_volume(int vol)
{
    joyinside_set_vol(vol);
}

static int ui_get_volume(void)
{
    int vol = 80;                            // 默认音量(与 main 的 PLAYER_DEFAULT_VOLUME 一致)
    int stored = vol;
    if (get_info_by_key(JOYINSIDE_KV_DEV_VOL, (char *)&stored, sizeof(int)) == JOYINSIDE_OK) {
        vol = stored;
    }
    return vol;
}

static void ui_enter_sleep(void)
{
    app_enter_standby();                     // 断WS+停书+关US673+关屏(保WiFi), 双击唤醒
}

static const lvgl_app_hooks_t s_ui_hooks = {
    .set_volume  = ui_set_volume,
    .get_volume  = ui_get_volume,
    .enter_sleep = ui_enter_sleep,
};

void display_co5300_init(void)
{
    vbat_gpio_init();

    if (lcd_create_objects() != ESP_OK) {
        ESP_LOGE(TAG, "lcd create objects failed, skip display");
        return;
    }
    panel_power_up(false);              // 开机: 立即恢复亮度(开机画面由 UI 首绘, 不走整屏重绘回调)

    // 统一安装 GPIO 中断服务一次（触摸 INT 用）
    esp_err_t r = gpio_install_isr_service(0);
    if (r != ESP_OK && r != ESP_ERR_INVALID_STATE)
        ESP_LOGE(TAG, "gpio_install_isr_service failed: %s", esp_err_to_name(r));

    lvgl_app_set_first_frame_cb(on_lvgl_first_frame);   // 唤醒整屏重绘完回调恢复亮度(消绿屏)

    // 把面板交给 LVGL 跑界面(注入触摸取点回调 + 业务钩子:音量/sleep)
    lvgl_app_start(s_panel, s_io, display_co5300_touch_get_point, &s_ui_hooks);

    // 触摸中断读取任务: 钉 core1(与 LVGL 同核, 优先级5), 隔离于 core1 不抢 core0 的 BT/WiFi/US673。
    xTaskCreatePinnedToCore(touch_task, "tp_int", 4 * 1024, NULL, 5, NULL, 1);
}
