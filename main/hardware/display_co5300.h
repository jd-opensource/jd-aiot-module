/**
 * display_co5300.h
 *
 * 板级集成：CO5300 QSPI AMOLED + CHSC6417 触摸（ZYXM2604-01 主板）。
 * 显示走乐鑫官方组件 esp_lcd_co5300（QSPI panel_io + DMA），为后续 LVGL 打底。
 */

#ifndef DISPLAY_CO5300_H
#define DISPLAY_CO5300_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * 一把初始化：使能屏电源 → SPI QSPI 总线 → co5300 点屏 → 启动变色 demo；
 * 同时初始化触摸 I2C 并启动触摸轮询任务。开机调用一次即可。
 * 深睡唤醒后 ESP32 会整机复位、app_main 重跑，本函数会再次把屏点起来。
 */
void display_co5300_init(void);

/*
 * 屏幕电源开关（低功耗用）。
 *   on=false: 关显示 + 拉低 OLED_VBAT_EN 给屏断电（最省电）。触摸芯片仍供电，可检测唤醒。
 *   on=true : 给屏上电 + 硬复位重跑初始化序列 + 点屏（断电后面板状态会丢失，必须重新 init）。
 * 注意：必须先调用过 display_co5300_init() 建立 panel 对象。
 */
void display_co5300_screen_power(bool on);

/*
 * 背光开关。AMOLED 无物理背光，这里等价于亮度命令(0x51)：on→满亮度，off→0。
 * 仅在屏幕已上电时有效。
 */
void display_co5300_backlight(bool on);

/* 设置亮度百分比 0..100（0x51）。仅在屏幕已上电时有效。 */
void display_co5300_set_brightness(uint8_t percent);

/* 屏幕当前是否处于上电点亮状态。 */
bool display_co5300_is_on(void);

/*
 * 低功耗：把触摸 INT(IO2) 切成 deep-sleep 唤醒脚（ext1，低电平唤醒）。
 * 睡前调用：先摘掉运行时的数字 GPIO 中断，再把 IO2 交给 RTC 控制器并锁定电平。
 * 本函数不进入睡眠，调用方随后自行 esp_deep_sleep_start()。
 * 典型睡前序列：display_co5300_screen_power(false) → display_co5300_touch_set_wakeup() → 进睡眠。
 */
void display_co5300_touch_set_wakeup(void);

/*
 * 低功耗：把触摸 INT(IO2) 切回运行时的外部中断脚（下降沿）。
 * 会先释放可能存在的 RTC hold（deep-sleep 唤醒后 hold 仍保持，不释放则数字 GPIO 配置不生效），
 * 再重挂中断。deep-sleep 唤醒是整机复位，display_co5300_init() 会自动走到这步；
 * 若用 light-sleep（不复位），唤醒后需手动调用本函数。
 */
void display_co5300_touch_set_interrupt(void);

#ifdef __cplusplus
}
#endif

#endif /* DISPLAY_CO5300_H */
