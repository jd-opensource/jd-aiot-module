/**
 * lvgl_app.c
 *
 * LVGL 9.3 接入 CO5300 QSPI 面板的显示 port。
 *
 * 要点(防撕裂:渲染与传输分离)：
 *  - LVGL 整帧渲染到 PSRAM 帧缓冲(纯 CPU 写,不涉及 DMA/bounce);FULL 渲染模式。
 *  - flush 时先等 TE(vblank),再把整帧按 band 逐段: 拷进固定内部 DMA 缓冲 → DMA 推屏 → 等这段传完再发下一段。
 *    每段 DMA(~233us)+拷贝(~15us) 快于扫描线跨该段(~356us)→ 始终跑在扫描线前 → 物理不撕裂。
 *  - 严格一段一发一等: DMA 完成回调(on_color_trans_done)与本段 take 天生 1:1, 不跨段串账;
 *    take 带超时兜底, 回调异常没来也只丢一帧+打日志, 绝不硬冻结 LVGL 任务。
 *  - 固定内部 band 缓冲开机一次性申请、常驻:零 per-flush 分配、无 PSRAM bounce、不与 WiFi 抢内部 RAM。
 *    (直接把 PSRAM 帧缓冲交 esp_lcd 会触发每帧等尺寸内部 bounce→碎片化→WiFi OOM,见 memory。)
 *  - CO5300 要 RGB565 高字节在前，故 DMA 前对 band 缓冲做 lv_draw_sw_rgb565_swap。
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
#include "esp_spiffs.h"                // images 分区(底图 .raw)只读挂载
#include "screens_ui.h"               // 三屏 UI(A-控件-B)
#include "raw_img_decoder.h"          // 无头 RAW RGB565 图解码器(走 LVGL 缓存)

static const char *TAG = "lvgl";

#define LCD_H_RES        466
#define LCD_V_RES        466
#define LVGL_BAND_LINES  10                 // DMA 中转 band 行数(固定内部缓冲, 乒乓); 每段 466*10*2=9.3KB
#define PIN_OLED_TE      GPIO_NUM_16        // 撕裂同步信号(面板每帧 vblank 给一个脉冲)

static lv_display_t           *s_disp;
static esp_lcd_panel_handle_t  s_panel;
static SemaphoreHandle_t       s_te_sem;         // TE 脉冲信号量
static uint8_t                *s_band[2];        // 固定内部 DMA 中转缓冲(乒乓): 开机申请常驻, 零 per-flush 分配
static SemaphoreHandle_t       s_dma_done;       // 每段 DMA 传完由 on_flush_ready 给出(计数信号量)
static lvgl_touch_read_cb_t    s_touch_read;     // 触摸取点回调(板级注入)
static const lvgl_app_hooks_t *s_app_hooks;      // 业务钩子(音量/sleep, 板级注入; 指向常驻结构)
static volatile bool           s_need_full_refresh; // 置位后 LVGL 任务下一轮整屏重绘(亮屏恢复内容)
static volatile bool           s_panel_ready = true; // 面板是否已上电就绪(关屏时置false, flush直接跳过推屏)
static TaskHandle_t            s_lvgl_task;      // LVGL 主任务句柄(供待机协作式暂停/唤醒)
static volatile bool           s_lvgl_paused;    // 待机暂停标志: lvgl_task 在循环顶部查它, 自己阻塞在安全点
static void                    (*s_first_frame_cb)(void); // 唤醒后整屏重绘完成的回调(板级用它恢复亮度, 消唤醒绿屏)

/* 注册"唤醒后首帧画完"回调: 唤醒时板级把亮度压0点屏(盖GRAM垃圾), LVGL整屏重绘完回调恢复亮度。 */
void lvgl_app_set_first_frame_cb(void (*cb)(void))
{
    s_first_frame_cb = cb;
}

/* 请求整屏重绘(线程安全): 只置标志, 实际重绘在 lvgl_task 里做, 不跨线程调 LVGL。 */
void lvgl_app_request_refresh(void)
{
    s_need_full_refresh = true;
}

/* 待机低功耗: 暂停(true)/恢复(false) LVGL 主任务, 熄屏待机期停掉 100ms 空跑循环以延长 light sleep。
 * ★协作式, 不用 vTaskSuspend: 外部强挂会把任务停在正跑 esp_lcd/SPI/TE 刷屏、持 SPI/DMA 的点上,
 *   实测会卡死 light sleep(enter=0, 100mA)。故只置标志, 由 lvgl_task 在循环顶部(安全点, 不持刷屏资源)
 *   自行阻塞; 恢复时清标志 + 发通知唤醒。 */
void lvgl_app_pause(bool pause)
{
    if (pause) {
        s_lvgl_paused = true;            // lvgl_task 完成当前迭代后在循环顶部自行阻塞
    } else {
        s_lvgl_paused = false;
        if (s_lvgl_task) xTaskNotifyGive(s_lvgl_task);   // 唤醒被阻塞的 lvgl_task
    }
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

/* LVGL 时基：返回毫秒（lv_tick_set_cb） */
static uint32_t lvgl_tick_get_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* panel_io DMA 传输完成回调（SPI 中断上下文）：本段 band 传完, 给信号量放行等待中的 flush */
static bool IRAM_ATTR on_flush_ready(esp_lcd_panel_io_handle_t io,
                                     esp_lcd_panel_io_event_data_t *edata, void *user_ctx)
{
    BaseType_t hp = pdFALSE;
    xSemaphoreGiveFromISR(s_dma_done, &hp);
    return hp == pdTRUE;
}

/* LVGL 刷屏回调(FULL 模式, area=整屏, px_map=PSRAM 帧缓冲):
 * 等 TE 对齐 vblank → 整帧按 band 逐段: 拷入固定内部缓冲 → DMA 推屏 → 等这段传完再发下一段。
 * 严格串行(每段一发一等), give/take 天生 1:1 不会算错; 等待带超时兜底, 回调没来也只丢帧不死锁。
 * 每段 DMA ~233us + 拷贝 ~15us < 扫描线跨该段 ~356us → 始终领先扫描线 → 物理不撕裂。 */
static void lvgl_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    if (!s_panel_ready) {                      // 熄屏/断电中: 不碰面板, 直接完成本次 flush
        lv_display_flush_ready(disp);
        return;
    }

    while (xSemaphoreTake(s_dma_done, 0) == pdTRUE) { }  // 清掉上一帧超时残留的迟到 give, 防跨帧串账

    xSemaphoreTake(s_te_sem, 0);                       // 清掉旧脉冲
    xSemaphoreTake(s_te_sem, pdMS_TO_TICKS(100));      // 等新 vblank(超时兜底, TE 没接也不卡死)

    const int w = area->x2 - area->x1 + 1;
    const int y0 = area->y1;
    const int h = area->y2 - area->y1 + 1;
    const size_t row_bytes = (size_t)w * 2;
    for (int y = 0, bi = 0; y < h; y += LVGL_BAND_LINES, bi++) {
        int lines = (h - y < LVGL_BAND_LINES) ? (h - y) : LVGL_BAND_LINES;
        uint8_t *bb = s_band[bi & 1];
        memcpy(bb, px_map + (size_t)y * row_bytes, (size_t)lines * row_bytes);
        lv_draw_sw_rgb565_swap(bb, (uint32_t)w * lines);   // 面板要 MSB 在前
        esp_err_t err = esp_lcd_panel_draw_bitmap(s_panel, area->x1, y0 + y, area->x1 + w, y0 + y + lines, bb);
        if (err != ESP_OK) {                               // 内部缓冲直传一般不会失败; 失败则丢帧不死锁
            ESP_LOGW(TAG, "draw_bitmap band failed: %s (drop frame)", esp_err_to_name(err));
            break;
        }
        // 等这一段 DMA 真正传完再复用缓冲/发下一段。100ms 远大于实际 ~233us:
        // 正常永远秒回; 若回调异常没来则超时丢帧(打一次日志), 绝不硬冻结。
        if (xSemaphoreTake(s_dma_done, pdMS_TO_TICKS(100)) != pdTRUE) {
            ESP_LOGW(TAG, "band DMA done timeout (on_color_trans_done not firing?) — drop frame");
            break;
        }
    }
    lv_display_flush_ready(disp);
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
    screens_ui_init(s_app_hooks);              // 三屏 UI(A图 - 控件 - B图)
    ESP_LOGI(TAG, "lvgl content started");
    while (1) {
        if (s_lvgl_paused) {                   // 待机暂停(安全点): 阻塞至恢复, 不再空跑唤醒 CPU
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;                          // 唤醒后回顶部复查(恢复时 s_lvgl_paused 已清)
        }
        bool full = s_need_full_refresh;       // 本轮是否整屏重绘(唤醒恢复), 用于画完后回调恢复亮度
        if (full) {                            // 亮屏后整屏重绘(在 LVGL 任务内做, 线程安全)
            s_need_full_refresh = false;
            lv_obj_t *scr = lv_screen_active();
            if (scr) lv_obj_invalidate(scr);
        }
        uint32_t idle = lv_timer_handler();    // 返回距下次任务的毫秒(无任务时为很大值)
        if (full && s_first_frame_cb) s_first_frame_cb();   // 整屏已渲染+同步flush到GRAM, 通知板级恢复亮度
        if (idle > 100) idle = 100;            // 限幅(含 LV_NO_TIMER_READY=UINT32_MAX 情况)
        TickType_t d = pdMS_TO_TICKS(idle);
        if (d == 0) d = 1;                     // idle=0 时至少让出 1 tick(FreeRTOS 1000Hz=1ms)，否则饿死 IDLE 触发看门狗
        vTaskDelay(d);
    }
}

void lvgl_app_start(esp_lcd_panel_handle_t panel, esp_lcd_panel_io_handle_t io,
                    lvgl_touch_read_cb_t touch_read, const lvgl_app_hooks_t *hooks)
{
    s_panel = panel;
    s_touch_read = touch_read;
    s_app_hooks = hooks;

    lv_init();
    lv_tick_set_cb(lvgl_tick_get_ms);
    raw_img_decoder_init();                    // 注册无头 RAW RGB565 图解码器(底图走它 + LVGL 缓存)

    // 挂载 images 分区(SPIFFS,只读)到 /images;配合 LV_FS_STDIO(letter 'S' → /images/),
    // UI 用 "S:baby.raw" 即读到 /images/baby.raw。只读挂载,失败不阻断(仅底图不可用)。
    esp_vfs_spiffs_conf_t spiffs_cfg = {
        .base_path = "/images",
        .partition_label = "images",
        .max_files = 2,
        .format_if_mount_failed = false,
    };
    esp_err_t serr = esp_vfs_spiffs_register(&spiffs_cfg);
    if (serr != ESP_OK) {
        ESP_LOGW(TAG, "images spiffs mount failed: %s (底图不可用,控件屏仍正常)", esp_err_to_name(serr));
    }

    s_disp = lv_display_create(LCD_H_RES, LCD_V_RES);

    // LVGL 整帧渲染缓冲:PSRAM(纯 CPU 渲染, 不涉及 DMA/bounce)。FULL 模式:每次渲染整帧, flush 一次推整屏。
    size_t fb_bytes = (size_t)LCD_H_RES * LCD_V_RES * 2;
    void *fb = heap_caps_malloc(fb_bytes, MALLOC_CAP_SPIRAM);
    // 固定内部 DMA 中转缓冲 x2(乒乓):开机一次性申请、常驻——零 per-flush 分配、无 PSRAM bounce、不抢 WiFi 内存。
    // flush 时整帧按 band 拷进这里再连续 DMA(见 lvgl_flush_cb)。
    size_t band_bytes = (size_t)LCD_H_RES * LVGL_BAND_LINES * 2;
    s_band[0] = heap_caps_malloc(band_bytes, MALLOC_CAP_DMA);
    s_band[1] = heap_caps_malloc(band_bytes, MALLOC_CAP_DMA);
    if (!fb || !s_band[0] || !s_band[1]) {
        ESP_LOGE(TAG, "LVGL buffer alloc failed (fb %u PSRAM / band %u x2 internal)",
                 (unsigned)fb_bytes, (unsigned)band_bytes);
        return;
    }
    s_dma_done = xSemaphoreCreateCounting(8, 0);   // 每段 DMA 完成计数(乒乓最多 2 段在途, 留余量)
    ESP_LOGI(TAG, "LVGL fb %u PSRAM(FULL) + band %u x2 internal DMA (anti-tear band transfer)",
             (unsigned)fb_bytes, (unsigned)band_bytes);
    ESP_LOGW(TAG, "free internal RAM after LVGL buf: %u bytes (PSRAM free %u)",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    lv_display_set_buffers(s_disp, fb, NULL, fb_bytes, LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_flush_cb(s_disp, lvgl_flush_cb);

    // 注册 DMA 完成回调到 panel_io（覆盖建 io 时的 NULL），每段传完给 s_dma_done
    const esp_lcd_panel_io_callbacks_t cbs = { .on_color_trans_done = on_flush_ready };
    esp_lcd_panel_io_register_event_callbacks(io, &cbs, s_disp);

    // TE 撕裂同步:配 OLED_TE(IO16) 上升沿中断(GPIO 中断服务已在 display_co5300_init 安装)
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

    // 触摸输入设备（指针型）：UI 的左右滑动/点击/手势都靠它
    lv_indev_t *indev = lv_indev_create();
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, lvgl_touch_read_cb);
    lv_indev_set_display(indev, s_disp);

    // LVGL 任务钉在 APP 核(core 1)、低优先级:渲染只占 core 1,core 0 留给 WiFi/US673/音频/MP3，
    // 且被更高优先级任务抢占,确保屏幕不抢 AI 主业务的 CPU。
    xTaskCreatePinnedToCore(lvgl_task, "lvgl", 8 * 1024, NULL, 3, &s_lvgl_task, 1);
}
