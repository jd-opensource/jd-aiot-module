/**
 * lvgl_app.h
 *
 * LVGL 9.3 显示 port：把已建好的 esp_lcd 面板注册成 LVGL 显示器并跑 UI。
 * 与具体硬件驱动解耦——触摸取点通过回调注入，故本组件不依赖任何板级模块。
 */

#ifndef LVGL_APP_H
#define LVGL_APP_H

#include <stdbool.h>
#include <stdint.h>

#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * 读取当前触摸点的回调：把最近坐标写入 x、y 指向的变量，返回值=当前是否按下。
 * 由板级(如 display_co5300)提供并在 lvgl_app_start 传入，使 LVGL port 不认识具体触摸驱动。
 */
typedef bool (*lvgl_touch_read_cb_t)(int16_t *x, int16_t *y);

/*
 * 业务钩子：控件屏(音量/sleep)靠它回调到板级/main 侧,使 lvgl_port 不直接依赖 main。
 *  - set_volume/get_volume：音量 0..100；enter_sleep：进入熄屏(低功耗)。
 * 允许传 NULL 或成员为 NULL(UI 会做空判)。
 */
typedef struct {
    void (*set_volume)(int vol);
    int  (*get_volume)(void);
    void (*enter_sleep)(void);
} lvgl_app_hooks_t;

/*
 * 启动 LVGL：lv_init → 建显示器(部分刷新,双缓冲内部DMA) → 注册刷屏回调 → 起 LVGL 任务跑 UI。
 * panel/io 为板级建好的 esp_lcd 句柄；touch_read 为触摸取点回调(传 NULL 则不建输入设备)；
 * hooks 为业务钩子(音量/sleep,可传 NULL)。
 */
void lvgl_app_start(esp_lcd_panel_handle_t panel, esp_lcd_panel_io_handle_t io,
                    lvgl_touch_read_cb_t touch_read, const lvgl_app_hooks_t *hooks);

/*
 * 请求下一轮整屏重绘（线程安全）。灭屏→亮屏后面板 GRAM 已丢，调用它让 LVGL 在自己的任务里
 * 整屏重画一次恢复内容。可从任意任务调用（只置一个标志，实际重绘发生在 LVGL 任务）。
 */
void lvgl_app_request_refresh(void);

/* 待机低功耗: 挂起(true)/恢复(false) LVGL 主任务, 熄屏待机期停掉 100ms 空跑循环以延长 light sleep。 */
void lvgl_app_pause(bool pause);

/* 注册"唤醒后整屏重绘完成"回调(消唤醒绿屏): 板级唤醒把亮度压0点屏盖住GRAM垃圾, 首帧画完由此回调恢复亮度。 */
void lvgl_app_set_first_frame_cb(void (*cb)(void));

/*
 * 设置面板是否就绪(已上电点亮)。板级在点屏完成后置 true、关屏断电前置 false。
 * 面板未就绪时 flush_cb 直接完成本次 flush 不推屏——既避免与关屏/复位序列并发访问面板,
 * 也免去熄屏期每帧空等 TE 的 100ms 超时。
 */
void lvgl_app_set_panel_ready(bool ready);

#ifdef __cplusplus
}
#endif

#endif /* LVGL_APP_H */
