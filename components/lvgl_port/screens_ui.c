/**
 * screens_ui.c — 见 .h 头注释。三屏环形:A(图) — 控件 — B(图)。
 */
#include "screens_ui.h"

#include "lvgl.h"
#include "esp_log.h"

#include <time.h>

static const char *TAG = "ui";

#define UI_SCREEN_W  466          /* 圆屏分辨率(时钟/日期标签固定满宽,文字居中,避免宽度变化左右抖) */

/* 屏索引:环形顺序 A - 控件 - B */
#define SCR_A     0
#define SCR_CTRL  1
#define SCR_B     2
#define SCR_CNT   3

static lv_obj_t                *s_scr[SCR_CNT];
static int                      s_idx = SCR_CTRL;
static const lvgl_app_hooks_t  *s_hooks;
static lv_obj_t                *s_clock_label;
static lv_obj_t                *s_date_label;
static lv_obj_t                *s_vol_label;

/* 环形切换 + 瞬切(无动画) */
static void show_screen(int idx)
{
    idx = ((idx % SCR_CNT) + SCR_CNT) % SCR_CNT;
    s_idx = idx;
    lv_screen_load(s_scr[idx]);
}

/* 左右滑动:右滑前进(控件→B→A→控件),左滑后退(控件→A→B→控件) */
static void gesture_cb(lv_event_t *e)
{
    LV_UNUSED(e);
    lv_indev_t *indev = lv_indev_active();
    if (!indev) return;

    lv_dir_t dir = lv_indev_get_gesture_dir(indev);
    if (dir == LV_DIR_RIGHT) {
        show_screen(s_idx + 1);
        lv_indev_wait_release(indev);   // 防同一次手势重复触发
    } else if (dir == LV_DIR_LEFT) {
        show_screen(s_idx - 1);
        lv_indev_wait_release(indev);
    }
}

/* 音量:拖动实时更新百分比标签,松手才真正应用(避免拖动期狂写 NVS) */
static void volume_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t *slider = lv_event_get_target(e);
    int v = (int)lv_slider_get_value(slider);

    if (code == LV_EVENT_VALUE_CHANGED) {
        lv_label_set_text_fmt(s_vol_label, "%d%%", v);
    } else if (code == LV_EVENT_RELEASED) {
        if (s_hooks && s_hooks->set_volume) s_hooks->set_volume(v);
    }
}

static void sleep_cb(lv_event_t *e)
{
    LV_UNUSED(e);
    if (s_hooks && s_hooks->enter_sleep) s_hooks->enter_sleep();
}

/* 每秒查一次,但仅在 HH:MM(或日期)真正变化时才重绘,减少局部刷新→撕裂;
 * NTP 未同步(年份<2020)时显示占位。 */
static void clock_timer_cb(lv_timer_t *t)
{
    LV_UNUSED(t);
    static char last_clock[16] = "";
    static char last_date[32]  = "";

    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);

    char cbuf[16];
    char dbuf[32];
    if (tm_now.tm_year + 1900 < 2020) {
        lv_strcpy(cbuf, "--:--:--");
        lv_strcpy(dbuf, "sync time...");
    } else {
        strftime(cbuf, sizeof(cbuf), "%H:%M:%S", &tm_now);
        strftime(dbuf, sizeof(dbuf), "%a  %m-%d", &tm_now);   /* ASCII,Montserrat 可渲染 */
    }

    if (lv_strcmp(cbuf, last_clock) != 0) {
        lv_strcpy(last_clock, cbuf);
        lv_label_set_text(s_clock_label, cbuf);
    }
    if (lv_strcmp(dbuf, last_date) != 0) {
        lv_strcpy(last_date, dbuf);
        lv_label_set_text(s_date_label, dbuf);
    }
}

/* 整屏底图屏(A/B):黑底 + 居中整屏 .raw 图 + 手势 */
static lv_obj_t *build_image_screen(const char *src)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *img = lv_image_create(scr);
    lv_image_set_src(img, src);
    lv_obj_center(img);

    lv_obj_add_event_cb(scr, gesture_cb, LV_EVENT_GESTURE, NULL);
    return scr;
}

/* 控件屏:时钟 / 音量滑条 / Sleep 按钮(圆屏内切圆内布局) */
static lv_obj_t *build_ctrl_screen(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0E1116), 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    /* 时钟(大号):固定满宽 + 文字居中,数字宽度变化时不再左右抖 */
    s_clock_label = lv_label_create(scr);
    lv_obj_set_style_text_font(s_clock_label, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(s_clock_label, lv_color_white(), 0);
    lv_obj_set_width(s_clock_label, UI_SCREEN_W);
    lv_obj_set_style_text_align(s_clock_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(s_clock_label, "--:--:--");
    lv_obj_align(s_clock_label, LV_ALIGN_TOP_MID, 0, 92);

    /* 日期:同样固定满宽居中 */
    s_date_label = lv_label_create(scr);
    lv_obj_set_style_text_font(s_date_label, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_date_label, lv_color_hex(0x8B93A0), 0);
    lv_obj_set_width(s_date_label, UI_SCREEN_W);
    lv_obj_set_style_text_align(s_date_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(s_date_label, "sync time...");
    lv_obj_align(s_date_label, LV_ALIGN_TOP_MID, 0, 158);

    /* 音量图标 */
    lv_obj_t *vicon = lv_label_create(scr);
    lv_obj_set_style_text_font(vicon, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(vicon, lv_color_hex(0xB0B6C0), 0);
    lv_label_set_text(vicon, LV_SYMBOL_VOLUME_MAX);
    lv_obj_align(vicon, LV_ALIGN_CENTER, -150, 0);

    /* 音量滑条 0..100 */
    int vol0 = (s_hooks && s_hooks->get_volume) ? s_hooks->get_volume() : 50;
    if (vol0 < 0) vol0 = 0; else if (vol0 > 100) vol0 = 100;

    lv_obj_t *slider = lv_slider_create(scr);
    lv_obj_set_width(slider, 250);
    lv_obj_set_height(slider, 14);                       /* 加高轨道,更好按 */
    lv_obj_align(slider, LV_ALIGN_CENTER, 20, 0);
    lv_obj_set_ext_click_area(slider, 30);               /* 上下各扩 30px 命中区:按下落这条带都归滑条 */
    lv_obj_remove_flag(slider, LV_OBJ_FLAG_GESTURE_BUBBLE);  /* 关键:拖滑条的手势不冒泡到屏幕→不误触换屏 */
    lv_slider_set_range(slider, 0, 100);
    lv_slider_set_value(slider, vol0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(slider, lv_color_hex(0x2A2E37), LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider, lv_color_hex(0x3B82F6), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, lv_color_white(), LV_PART_KNOB);
    lv_obj_set_style_pad_all(slider, 8, LV_PART_KNOB);   /* 更大的旋钮 */
    lv_obj_add_event_cb(slider, volume_cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(slider, volume_cb, LV_EVENT_RELEASED, NULL);

    /* 音量百分比:固定满宽居中,数字宽度变化不抖 */
    s_vol_label = lv_label_create(scr);
    lv_obj_set_style_text_font(s_vol_label, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_vol_label, lv_color_hex(0x8B93A0), 0);
    lv_obj_set_width(s_vol_label, UI_SCREEN_W);
    lv_obj_set_style_text_align(s_vol_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text_fmt(s_vol_label, "%d%%", vol0);
    lv_obj_align(s_vol_label, LV_ALIGN_CENTER, 0, 44);

    /* Sleep 按钮 */
    lv_obj_t *btn = lv_button_create(scr);
    lv_obj_set_size(btn, 150, 60);
    lv_obj_align(btn, LV_ALIGN_BOTTOM_MID, 0, -78);
    lv_obj_remove_flag(btn, LV_OBJ_FLAG_GESTURE_BUBBLE);  /* 按钮上的手势也不冒泡换屏 */
    lv_obj_set_style_bg_color(btn, lv_color_hex(0x3B82F6), 0);
    lv_obj_set_style_radius(btn, 30, 0);
    lv_obj_set_style_shadow_width(btn, 24, 0);
    lv_obj_set_style_shadow_color(btn, lv_color_hex(0x3B82F6), 0);
    lv_obj_set_style_shadow_opa(btn, LV_OPA_40, 0);
    lv_obj_add_event_cb(btn, sleep_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *blabel = lv_label_create(btn);
    lv_obj_set_style_text_font(blabel, &lv_font_montserrat_20, 0);
    lv_label_set_text(blabel, LV_SYMBOL_POWER "  Sleep");
    lv_obj_center(blabel);

    lv_obj_add_event_cb(scr, gesture_cb, LV_EVENT_GESTURE, NULL);
    return scr;
}

void screens_ui_init(const lvgl_app_hooks_t *hooks)
{
    s_hooks = hooks;

    s_scr[SCR_A]    = build_image_screen("S:baby.bin");
    s_scr[SCR_CTRL] = build_ctrl_screen();
    s_scr[SCR_B]    = build_image_screen("S:baby2.bin");

    lv_timer_create(clock_timer_cb, 1000, NULL);
    show_screen(SCR_CTRL);   /* 默认控件屏 */

    ESP_LOGI(TAG, "screens ui ready (A - ctrl - B)");
}
