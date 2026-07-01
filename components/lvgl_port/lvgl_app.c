/**
 * lvgl_app.c
 *
 * LVGL 9.3 接入 CO5300 QSPI 面板的显示 port。
 *
 * 要点：
 *  - 刷屏缓冲用内部 DMA 内存(开机一次性分配,esp_lcd 直接 DMA,无 runtime 中转);部分刷新+双缓冲。
 *    (PSRAM 缓冲在本板不可靠:esp_lcd 默认路径每帧要借内部中转块,WiFi/BLE 活跃时借不到→丢帧。)
 *  - CO5300 要 RGB565 高字节在前，故 flush 前用 lv_draw_sw_rgb565_swap 交换字节。
 *  - DMA 传完(panel_io 的 on_color_trans_done)再 lv_display_flush_ready，双缓冲让渲染与传输重叠。
 *  - LVGL 内存走 CLIB malloc(→PSRAM, 见 sdkconfig)，不占内部 RAM。
 *  - 触摸取点通过回调注入(lvgl_app_start 的 touch_read)，本文件不依赖具体触摸驱动。
 */

#include "lvgl_app.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_log.h"

#include "lvgl.h"
#include "ui.h"                       // SquareLine 导出的 UI（components/ui）

static const char *TAG = "lvgl";

#define LCD_H_RES        466
#define LCD_V_RES        466
#define LVGL_BUF_LINES   10                 // 内部DMA缓冲行数(开机一次性分配,永不runtime失败);小尺寸省内部RAM
#define PIN_OLED_TE      GPIO_NUM_16        // 撕裂同步信号(面板每帧 vblank 给一个脉冲)

static lv_display_t           *s_disp;
static esp_lcd_panel_handle_t  s_panel;
static SemaphoreHandle_t       s_te_sem;         // TE 脉冲信号量
static volatile bool           s_frame_first;    // 本帧是否还没等过 TE(下一次 flush 是整帧第一块)
static lvgl_touch_read_cb_t    s_touch_read;     // 触摸取点回调(板级注入)
static volatile bool           s_need_full_refresh; // 置位后 LVGL 任务下一轮整屏重绘(亮屏恢复内容)
static volatile bool           s_panel_ready = true; // 面板是否已上电就绪(关屏时置false, flush直接跳过推屏)

/* 请求整屏重绘(线程安全): 只置标志, 实际重绘在 lvgl_task 里做, 不跨线程调 LVGL。 */
void lvgl_app_request_refresh(void)
{
    s_need_full_refresh = true;
}

/* 面板就绪门控(线程安全): 板级点屏后置true / 关屏断电前置false。未就绪时 flush_cb 不碰面板。 */
void lvgl_app_set_panel_ready(bool ready)
{
    s_panel_ready = ready;
}

/* TE 中断(IO16 上升沿=面板进入 vblank):给信号量 */
static void IRAM_ATTR te_isr(void *arg)
{
    BaseType_t hp = pdFALSE;
    xSemaphoreGiveFromISR(s_te_sem, &hp);
    if (hp == pdTRUE) portYIELD_FROM_ISR();
}

/* 每帧刷新开始:标记"下一块 flush 是整帧第一块",用来在那一刻等 TE 对齐 vblank */
static void refr_start_cb(lv_event_t *e)
{
    (void)e;
    s_frame_first = true;
}

/* LVGL 时基：返回毫秒（lv_tick_set_cb） */
static uint32_t lvgl_tick_get_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* panel_io DMA 传输完成回调（SPI 中断上下文）：通知 LVGL 这一块刷完了 */
static bool on_flush_ready(esp_lcd_panel_io_handle_t io,
                           esp_lcd_panel_io_event_data_t *edata, void *user_ctx)
{
    lv_display_flush_ready((lv_display_t *)user_ctx);
    return false;
}

/* LVGL 刷屏回调：整帧第一块先等 TE(对齐 vblank,减少撕裂),再字节序交换 + esp_lcd 推屏 */
static void lvgl_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    if (!s_panel_ready) {                      // 熄屏/断电中: 不碰面板, 直接完成本次 flush(免与复位竞争+免空等TE)
        lv_display_flush_ready(disp);
        return;
    }
    if (s_frame_first) {                       // 整帧第一块:等下一个 TE(vblank)再起笔
        s_frame_first = false;
        xSemaphoreTake(s_te_sem, 0);                       // 清掉旧的脉冲
        xSemaphoreTake(s_te_sem, pdMS_TO_TICKS(100));      // 等新的 vblank(超时兜底,TE 没接也不卡死)
    }
    int w = area->x2 - area->x1 + 1;
    int h = area->y2 - area->y1 + 1;
    lv_draw_sw_rgb565_swap(px_map, (uint32_t)w * h);   // 面板要 MSB 在前
    esp_err_t err = esp_lcd_panel_draw_bitmap(s_panel, area->x1, area->y1, area->x2 + 1, area->y2 + 1, px_map);
    if (err != ESP_OK) {
        // 送屏失败(如内部中转缓冲一时借不到)→ DMA 完成回调不会触发,必须手动通知 LVGL 本次 flush 结束,
        // 否则 LVGL 会在 wait_for_flushing 里死等 → IDLE 饿死 → 看门狗复位。宁可丢一帧,绝不死锁。
        ESP_LOGW(TAG, "draw_bitmap failed: %s (drop frame)", esp_err_to_name(err));
        lv_display_flush_ready(disp);
    }
}

/* LVGL 触摸输入设备 read_cb:把板级注入的触摸取点喂给 LVGL(滑动/点击/手势靠它) */
static void lvgl_touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    int16_t x = 0, y = 0;
    bool pressed = s_touch_read ? s_touch_read(&x, &y) : false;
    data->point.x = x;
    data->point.y = y;
    data->state = pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

/* LVGL 主任务：先建界面，再循环处理 LVGL 定时器 */
static void lvgl_task(void *arg)
{
    ui_init();                                 // SquareLine 导出的界面
    ESP_LOGI(TAG, "lvgl content started");
    while (1) {
        if (s_need_full_refresh) {             // 亮屏后整屏重绘(在 LVGL 任务内做, 线程安全)
            s_need_full_refresh = false;
            lv_obj_t *scr = lv_screen_active();
            if (scr) lv_obj_invalidate(scr);
        }
        uint32_t idle = lv_timer_handler();    // 返回距下次任务的毫秒(无任务时为很大值)
        if (idle > 100) idle = 100;            // 限幅(含 LV_NO_TIMER_READY=UINT32_MAX 情况)
        TickType_t d = pdMS_TO_TICKS(idle);
        if (d == 0) d = 1;                     // idle=0 时至少让出 1 tick(FreeRTOS 1000Hz=1ms)，否则饿死 IDLE 触发看门狗
        vTaskDelay(d);
    }
}

void lvgl_app_start(esp_lcd_panel_handle_t panel, esp_lcd_panel_io_handle_t io,
                    lvgl_touch_read_cb_t touch_read)
{
    s_panel = panel;
    s_touch_read = touch_read;

    lv_init();
    lv_tick_set_cb(lvgl_tick_get_ms);

    s_disp = lv_display_create(LCD_H_RES, LCD_V_RES);

    // 绘制缓冲：内部 DMA 内存（开机一次性分配,必成功;之后 esp_lcd 直接 DMA,无 runtime 中转,不会像
    // PSRAM 方案那样在动画时借不到内存而丢帧）。小行数=省内部 RAM。双缓冲,第二块拿不到就退化单缓冲。
    size_t buf_bytes = (size_t)LCD_H_RES * LVGL_BUF_LINES * 2;
    void *buf1 = heap_caps_malloc(buf_bytes, MALLOC_CAP_DMA);
    void *buf2 = heap_caps_malloc(buf_bytes, MALLOC_CAP_DMA);
    if (!buf1) {
        ESP_LOGE(TAG, "LVGL draw buffer alloc failed (%u bytes internal DMA)", (unsigned)buf_bytes);
        return;
    }
    ESP_LOGI(TAG, "LVGL draw buf %u bytes x%d (internal DMA)", (unsigned)buf_bytes, buf2 ? 2 : 1);
    ESP_LOGW(TAG, "free internal RAM after LVGL buf: %u bytes (PSRAM free %u)",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    lv_display_set_buffers(s_disp, buf1, buf2, buf_bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(s_disp, lvgl_flush_cb);

    // 注册 DMA 完成回调到 panel_io（覆盖建 io 时的 NULL），用来通知 LVGL flush_ready
    const esp_lcd_panel_io_callbacks_t cbs = { .on_color_trans_done = on_flush_ready };
    esp_lcd_panel_io_register_event_callbacks(io, &cbs, s_disp);

    // TE 撕裂同步:配 OLED_TE(IO16) 上升沿中断 + 每帧开始打标记(GPIO 中断服务已在 display_co5300_init 安装)
    s_te_sem = xSemaphoreCreateBinary();
    gpio_config_t te_io = {
        .pin_bit_mask = (1ULL << PIN_OLED_TE),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_POSEDGE,
    };
    gpio_config(&te_io);
    gpio_isr_handler_add(PIN_OLED_TE, te_isr, NULL);
    lv_display_add_event_cb(s_disp, refr_start_cb, LV_EVENT_REFR_START, NULL);

    // 触摸输入设备（指针型）：UI 的左右滑动/点击/手势都靠它
    lv_indev_t *indev = lv_indev_create();
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, lvgl_touch_read_cb);
    lv_indev_set_display(indev, s_disp);

    // LVGL 任务钉在 APP 核(core 1)、低优先级:渲染只占 core 1,core 0 留给 WiFi/US673/音频/MP3，
    // 且被更高优先级任务抢占,确保屏幕不抢 AI 主业务的 CPU。
    xTaskCreatePinnedToCore(lvgl_task, "lvgl", 8 * 1024, NULL, 3, NULL, 1);
}
