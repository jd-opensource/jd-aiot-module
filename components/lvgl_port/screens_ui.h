/**
 * screens_ui.h
 *
 * 三屏环形 UI:A(整屏底图) — 控件屏(时钟/音量/Sleep) — B(整屏底图)。
 *  - 左右滑动环形切换(A ← 控件 → B,B 再右滑回 A),瞬切无动画;
 *  - 底图走自定义 .raw 解码器 + LVGL 缓存(按需加载);
 *  - 控件屏时钟取本地时间(NTP 已同步),音量/Sleep 经业务钩子回调。
 */
#ifndef SCREENS_UI_H
#define SCREENS_UI_H

#include "lvgl_app.h"   /* lvgl_app_hooks_t */

#ifdef __cplusplus
extern "C" {
#endif

/* 在 LVGL 任务内(lv_init 之后)调用一次,建三屏并显示默认的控件屏。hooks 可为 NULL。 */
void screens_ui_init(const lvgl_app_hooks_t *hooks);

#ifdef __cplusplus
}
#endif

#endif /* SCREENS_UI_H */
