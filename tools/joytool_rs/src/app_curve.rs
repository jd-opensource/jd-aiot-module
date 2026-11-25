/* ========================== 曲线预览框架卡 ==========================
 * 职责：把待下发曲线参数绘成 Win32 GDI 网格、上限线和折线。
 *
 * 来源（入口 3）          关键链路（本模块）                    去向（出口 2）
 * ① 参数编辑/类型切换 ─► redraw_curve_preview ─► InvalidateRect ─► OnPaint
 * ② OnPaint ─► draw_curve_preview ─► 参数→101点 → GDI Polyline ─► 曲线画布
 * ③ 默认/非法参数 ─► draw_centered_text ─► DrawTextW ─► 状态说明
 *
 * [前置条件] 只在 Win32 UI 线程绘制；画笔/画刷用完即删，不泄漏 GDI 对象
 * ================================================================== */

use super::*;
use crate::audio::CurveParams;
use std::ffi::OsStr;
use std::iter;
use std::os::windows::ffi::OsStrExt;
use winapi::shared::windef::{HPEN, POINT, RECT};
use winapi::um::wingdi::{
    CreatePen, CreateSolidBrush, DeleteObject, Ellipse, LineTo, MoveToEx,
    Polyline, SelectObject, PS_SOLID, RGB,
};
use winapi::um::winuser::{DrawTextW, FillRect, GetClientRect, InvalidateRect, DT_CENTER, DT_VCENTER};

const GRID_COLOR: u32 = crate::theme::Rgb::from_hex(0x3a3f40).to_colorref();
const CURVE_COLOR: u32 = crate::theme::Rgb::from_hex(0x63d7d9).to_colorref();
const WARN_COLOR: u32 = crate::theme::Rgb::from_hex(0xe0b256).to_colorref();
const BACKGROUND_COLOR: u32 = crate::theme::Rgb::from_hex(0x242424).to_colorref();

/// 触发一次画布重绘；实际参数计算只在 OnPaint 中进行。
pub(super) fn redraw_curve_preview(app: &App) {
    if let Some(hwnd) = app.audio.curve_canvas.borrow().handle.hwnd() {
        unsafe {
            InvalidateRect(hwnd, std::ptr::null(), 1);
        }
    }
}

impl App {
    /// 在 audio.init 建好画布后绑定重绘事件。
    pub fn register_curve_handler(&self) {
        let canvas_handle = self.audio.curve_canvas.borrow().handle;
        let app_ptr = self as *const App as usize;
        let handler = nwg::full_bind_event_handler(&canvas_handle, move |event, data, _handle| {
            if event == nwg::Event::OnPaint {
                // App 在消息循环期间存活；shutdown 先解绑再销毁窗口。
                let app = unsafe { &*(app_ptr as *const App) };
                app.draw_curve_preview(&data);
            }
        });
        self.install_curve_handler(handler);
        self.redraw_curve_preview();
    }

    /// 保存曲线画布事件处理器，关窗时统一解绑。
    pub fn install_curve_handler(&self, handler: nwg::EventHandler) {
        *self.curve_handler.borrow_mut() = Some(handler);
    }

    /// 触发当前曲线预览重绘。
    pub fn redraw_curve_preview(&self) {
        redraw_curve_preview(self);
    }

    /// 用当前输入绘制完整预览；data 必须来自曲线画布的 OnPaint。
    pub fn draw_curve_preview(&self, data: &nwg::EventData) {
        let paint = data.on_paint();
        let ps = paint.begin_paint();
        let mut rect = ps.rcPaint; // 窗口首次绘制时只暴露局部区域，仍按完整画布计算坐标。
        if let Some(hwnd) = self.audio.curve_canvas.borrow().handle.hwnd()
        {
            unsafe { GetClientRect(hwnd, &mut rect); }
        }
        unsafe {
            let brush = CreateSolidBrush(BACKGROUND_COLOR);
            FillRect(ps.hdc, &rect, brush);
            DeleteObject(brush as _);
        }
        match self.current_curve_params() {
            Ok(CurveParams::Default) => draw_message(ps.hdc, &rect, "使用模组内置默认音量表"),
            Ok(curve) => draw_curve(self, ps.hdc, &rect, &curve),
            Err(error) => draw_message(ps.hdc, &rect, &format!("参数无效: {error}")),
        }
        paint.end_paint(&ps);
    }
}

/// 绘制网格、上限线和当前曲线。
fn draw_curve(app: &App, hdc: winapi::shared::windef::HDC, rect: &RECT, curve: &CurveParams) {
    let points = curve_points(curve);
    let layout = CurveLayout::new(rect);
    draw_grid(hdc, &layout);
    draw_limit(hdc, &layout);
    draw_polyline(hdc, &layout, &points);
    if matches!(curve, CurveParams::Custom(_)) {
        draw_custom_markers(hdc, &layout, &points);
    }
    let _ = app;
}

/// 绘图区边距与坐标换算。
struct CurveLayout {
    left: i32,
    right: i32,
    top: i32,
    bottom: i32,
}

impl CurveLayout {
    /// 从实际画布矩形计算绘图区，极小尺寸仍保持非负宽度。
    fn new(rect: &RECT) -> Self {
        Self {
            left: rect.left + 34,
            right: (rect.right - 10).max(rect.left + 35),
            top: rect.top + 10,
            bottom: (rect.bottom - 18).max(rect.top + 11),
        }
    }

    /// 音量档位映射到横坐标。
    fn x(&self, volume: usize) -> i32 {
        self.left + (self.right - self.left) * volume as i32 / 100
    }

    /// dB 映射到纵坐标，超出 0..-70 时贴边。
    fn y(&self, db: f64) -> i32 {
        let value = db.clamp(-70.0, 0.0);
        self.top + ((self.bottom - self.top) as f64 * (-value) / 70.0) as i32
    }
}

/// 绘制 10dB 横向网格和 20 档纵向网格。
fn draw_grid(hdc: winapi::shared::windef::HDC, layout: &CurveLayout) {
    let pen = create_pen(hdc, GRID_COLOR, 1);
    for db in (0..=70).step_by(10) {
        let y = layout.y(-(db as f64));
        line(hdc, layout.left, y, layout.right, y);
    }
    for volume in (0..=100).step_by(20) {
        let x = layout.x(volume);
        line(hdc, x, layout.top, x, layout.bottom);
    }
    delete_pen(hdc, pen);
}

/// 绘制 -1dB 模组增益上限线。
fn draw_limit(hdc: winapi::shared::windef::HDC, layout: &CurveLayout) {
    let pen = create_pen(hdc, WARN_COLOR, 1);
    let y = layout.y(-1.0);
    line(hdc, layout.left, y, layout.right, y);
    delete_pen(hdc, pen);
}

/// 绘制 101 个音量档位组成的曲线。
fn draw_polyline(hdc: winapi::shared::windef::HDC, layout: &CurveLayout, values: &[f64; 101]) {
    let points: Vec<POINT> = values.iter().enumerate()
        .map(|(volume, db)| POINT { x: layout.x(volume), y: layout.y(*db) })
        .collect();
    let pen = create_pen(hdc, CURVE_COLOR, 2);
    unsafe {
        Polyline(hdc, points.as_ptr(), points.len() as i32);
    }
    delete_pen(hdc, pen);
}

/// 标出自定义曲线的 11 个采样点。
fn draw_custom_markers(hdc: winapi::shared::windef::HDC, layout: &CurveLayout, values: &[f64; 101]) {
    let pen = create_pen(hdc, CURVE_COLOR, 2);
    for volume in [1, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100] {
        let x = layout.x(volume);
        let y = layout.y(values[volume]);
        unsafe {
            Ellipse(hdc, x - 2, y - 2, x + 2, y + 2);
        }
    }
    delete_pen(hdc, pen);
}

/// 在画布中央显示说明或错误。
fn draw_message(hdc: winapi::shared::windef::HDC, rect: &RECT, text: &str) {
    let mut text_rect = RECT {
        left: rect.left + 8,
        top: rect.top,
        right: rect.right - 8,
        bottom: rect.bottom,
    };
    let wide: Vec<u16> = OsStr::new(text).encode_wide().chain(iter::once(0)).collect();
    unsafe {
        DrawTextW(hdc, wide.as_ptr(), -1, &mut text_rect, DT_CENTER | DT_VCENTER);
    }
}

/// 画一条直线，调用方已选好当前画笔。
fn line(hdc: winapi::shared::windef::HDC, x1: i32, y1: i32, x2: i32, y2: i32) {
    unsafe {
        MoveToEx(hdc, x1, y1, std::ptr::null_mut());
        LineTo(hdc, x2, y2);
    }
}

/// 创建实线画笔并选入 DC，返回旧画笔以便恢复。
fn create_pen(hdc: winapi::shared::windef::HDC, color: u32, width: i32) -> HPEN {
    unsafe {
        let pen = CreatePen(PS_SOLID as i32, width, RGB(
            (color & 0xFF) as u8,
            ((color >> 8) & 0xFF) as u8,
            ((color >> 16) & 0xFF) as u8,
        ));
        SelectObject(hdc, pen as _);
        pen
    }
}

/// 删除画笔前先恢复默认库存黑色画笔，避免删除正在使用的对象。
fn delete_pen(hdc: winapi::shared::windef::HDC, pen: HPEN) {
    unsafe {
        let stock = winapi::um::wingdi::GetStockObject(winapi::um::wingdi::BLACK_PEN as i32);
        SelectObject(hdc, stock);
        DeleteObject(pen as _);
    }
}

/// 计算与 Python 一致的 101 个 dB 点，0 档按 -70dB 显示。
fn curve_points(curve: &CurveParams) -> [f64; 101] {
    let mut points = [-70.0; 101];
    match curve {
        CurveParams::Default => {}
        CurveParams::Log { max_db, min_db, k } => fill_log_points(&mut points, *max_db, *min_db, *k),
        CurveParams::Custom(samples) => fill_custom_points(&mut points, samples),
    }
    points
}

/// 对数曲线用 log1p 插值，K=0 退化为线性。
fn fill_log_points(points: &mut [f64; 101], max_db: f64, min_db: f64, k: f64) {
    for volume in 1..=100 {
        let t = (volume - 1) as f64 / 99.0;
        let fraction = if k <= 0.0 { t } else { (k * t).ln_1p() / k.ln_1p() };
        points[volume] = if volume == 100 { max_db } else { min_db + fraction * (max_db - min_db) };
    }
}

/// 自定义曲线在相邻采样点间线性插值。
fn fill_custom_points(points: &mut [f64; 101], samples: &[f64; 11]) {
    for volume in 1..=100 {
        let index = volume / 10;
        points[volume] = if index >= 10 {
            samples[10]
        }
        else {
            let v0 = if index == 0 { 1 } else { index * 10 };
            let v1 = (index + 1) * 10;
            let p0 = samples[index];
            let p1 = samples[index + 1];
            p0 + (p1 - p0) * (volume - v0) as f64 / (v1 - v0) as f64
        };
    }
}
