/**
 * display_co5300.h
 *
 * 板级集成：CO5300 QSPI AMOLED + CHSC6417 触摸（ZYXM2604-01 主板）。
 * 负责屏供电/SPI 总线/点屏，并把面板交给 LVGL（lvgl_app）跑 benchmark；
 * 触摸用 legacy I2C 中断读取，按下时打印坐标。
 */

#ifndef DISPLAY_CO5300_H
#define DISPLAY_CO5300_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 开机一把初始化：屏供电 → QSPI 点屏 → 启动 LVGL(benchmark) → 启动触摸中断读取。 */
void display_co5300_init(void);

/* 屏幕电源开关（低功耗用）。off=关显示+断 OLED_VBAT_EN；on=上电+复位重跑 init+点屏。 */
void display_co5300_screen_power(bool on);

/* 熄屏（低功耗但不深睡）：关显示+断 VBAT，触摸进双击手势模式；双击自动亮屏并恢复触摸（运行时唤醒，不重启）。 */
void display_co5300_screen_off(void);

/* 背光开关（AMOLED 无物理背光，等价亮度 0x51）。 */
void display_co5300_backlight(bool on);

/* 设置亮度百分比 0..100（0x51）。 */
void display_co5300_set_brightness(uint8_t percent);

/* 屏幕当前是否点亮。 */
bool display_co5300_is_on(void);

/*
 * 取最近一次触摸点（供 LVGL 输入设备 read_cb 用）。
 * 总会把最后已知坐标写入 x、y 指向的变量；返回值=当前是否按下。
 */
bool display_co5300_touch_get_point(int16_t *x, int16_t *y);

/* 低功耗：把触摸 INT(IO2) 切成 deep-sleep ext1 低电平唤醒源（睡前调，不进睡眠）。 */
void display_co5300_touch_set_wakeup(void);

/* 低功耗：把触摸 INT(IO2) 切回运行时下降沿中断脚（醒后/light-sleep 用）。 */
void display_co5300_touch_set_interrupt(void);

#ifdef __cplusplus
}
#endif

#endif /* DISPLAY_CO5300_H */
