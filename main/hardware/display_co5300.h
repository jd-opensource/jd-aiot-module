/**
 * display_co5300.h — CO5300 QSPI AMOLED + CHSC6417 触摸 板级集成（ZYXM2604-01）。
 * 屏供电/点屏并交 LVGL(lvgl_app); 触摸走 I2C 中断读取。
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

/* 取最近一次触摸点(供 LVGL 输入设备 read_cb 用): 写回最后坐标, 返回值=当前是否按下。 */
bool display_co5300_touch_get_point(int16_t *x, int16_t *y);

/* 低功耗：把触摸 INT(IO2) 切成 deep-sleep ext1 低电平唤醒源（睡前调，不进睡眠）。 */
void display_co5300_touch_set_wakeup(void);

/* 低功耗：把触摸 INT(IO2) 切回运行时下降沿中断脚（醒后/light-sleep 用）。 */
void display_co5300_touch_set_interrupt(void);

/* light sleep 唤醒源开关(IO2 电平唤醒)。因 CONFIG_PM_SLP_DISABLE_GPIO 睡时默认禁用所有 GPIO,
 * 必须对 IO2 gpio_sleep_sel_dis 保活才能唤醒; GPIO 唤醒仅支持电平(双击拉低=低电平触发)。 */
void display_co5300_touch_set_lightsleep_wakeup(bool en);

/* 供 light sleep exit 回调调用: 补发一次 touch 任务通知。light sleep 期间双击拉低 IO2 唤醒了
 * CPU, 但那个下降沿不会补触发 negedge ISR, touch 任务收不到通知 → 双击唤醒链断; 唤醒时补一发。 */
void display_co5300_touch_notify_wake(void);

#ifdef __cplusplus
}
#endif

#endif /* DISPLAY_CO5300_H */
