/* ========================== ui/kit 框架卡 ==========================
 * 职责：统一字体、卡片底色、扁平按钮与扁平滑块的绘制。
 *
 *   来源（入口 3）            关键链路（本模块）                       去向（出口 2）
 * ① 进程启动 ─► init ─► 按系统 DPI 建字体 ─► 全局默认字体 ─► 各控件
 * ② 主题切换 ─► apply_theme ─► 枚举子窗口 ─► 打角色/挂绘制回调 ─► 屏幕
 * ③ 页面构建 ─► card/button/text ─► 写窗口样式位 ─► 绘制回调读取
 *
 * [前置条件] init 必须在建主窗口前调用；apply_theme 必须在控件建好后调用。
 * 时序：建字体 → 建控件 → 标角色 → 应用主题 → 绘制。
 * 文件职责：kit.rs 只管外观 | theme.rs 管颜色数据 | win32.rs 管系统调用。
 * ================================================================== */

use crate::theme::{Palette, Rgb};
use native_windows_gui as nwg;
use std::sync::OnceLock;
use winapi::shared::minwindef::{BOOL, LPARAM, UINT, WPARAM};
use winapi::shared::windef::{HBRUSH, HDC, HFONT, HGDIOBJ, HWND, POINT, RECT};
use winapi::um::commctrl::{
    DefSubclassProc, RemoveWindowSubclass, SetWindowSubclass, TBM_GETCHANNELRECT,
    TBM_GETTHUMBRECT,
};
use winapi::um::uxtheme::SetWindowTheme;
use winapi::um::wingdi::{
    CreatePen, CreateSolidBrush, DC_BRUSH, DeleteObject, Ellipse, ExcludeClipRect, GetStockObject,
    LineTo, MoveToEx, PS_NULL, PS_SOLID, RoundRect, SelectObject, SetBkColor, SetBkMode,
    SetDCBrushColor, SetTextColor, TRANSPARENT,
};
use winapi::um::winuser::{
    BeginPaint, ClientToScreen, DrawTextW, EndPaint, EnumChildWindows, FillRect,
    GetClassNameW, GetClientRect, GetFocus, GetWindowDC, GetWindowRect, OffsetRect, ReleaseDC,
    GetDpiForSystem, GetParent, GetPropW, GetWindowLongW, GetWindowTextLengthW, GetWindowTextW,
    InvalidateRect, IsWindowEnabled, PAINTSTRUCT, RedrawWindow, SendMessageW, SetPropW,
    SetWindowLongW, TrackMouseEvent, GWL_STYLE, RDW_ALLCHILDREN, RDW_ERASE, RDW_INVALIDATE,
    TME_LEAVE, TRACKMOUSEEVENT, WM_CTLCOLORBTN, WM_CTLCOLOREDIT, WM_CTLCOLORLISTBOX,
    WM_CTLCOLORSTATIC, WM_ENABLE, WM_ERASEBKGND, WM_GETFONT, WM_KILLFOCUS, WM_LBUTTONDBLCLK,
    WM_LBUTTONDOWN, WM_LBUTTONUP, WM_MOUSEMOVE, WM_MOUSELEAVE, WM_NCDESTROY, WM_PAINT,
    WM_NCPAINT, WM_PRINTCLIENT, WM_SETFOCUS, WM_SETFONT, WS_CLIPCHILDREN,
};
use winapi::um::winuser::BM_GETCHECK;

/// 控件底色角色：决定卡片、页面、导航和状态栏的填充色。
#[derive(Clone, Copy, PartialEq, Eq)]
#[repr(u32)]
pub enum Role
{
    Page = 1,     // 页面底色，取 palette.bg。
    Card = 2,     // 圆角卡片，取 palette.card 并画描边。
    Nav = 3,      // 左侧导航，取 palette.nav_bg。
    Status = 4,   // 底部状态栏，取 palette.status_bg。
    Elevated = 5, // 抬高表面，取 palette.elevated。
}

/// 按钮外观，与 Python FlatButton 的风格表对应。
#[derive(Clone, Copy, PartialEq, Eq)]
#[repr(u32)]
pub enum ButtonKind
{
    Ghost = 0,   // 常规按钮：抬高底 + 描边。
    Primary = 1, // 主操作：强调色实心。
    Subtle = 2,  // 次要操作：常态透明，悬停才出现底色。
    Danger = 3,  // 危险操作：浅红底，悬停转实心红。
    Nav = 4,     // 左侧导航项：左对齐，选中用导航底色。
    Tab = 5,     // 顶部子页标签：选中用强调色实心。
}

/// 文字颜色与字体角色，只对 STATIC 标签生效。
#[derive(Clone, Copy, PartialEq, Eq)]
#[repr(u32)]
pub enum TextRole
{
    Muted = 1,         // 次要文字，取 palette.muted。
    Accent = 3,        // 强调文字，取 palette.accent_text。
    Title = 4,         // 卡片标题，使用 12pt 半粗体。
    Brand = 5,         // 应用名，使用 15pt 粗体。
    BrandSubMuted = 7, // 应用名副标题，使用 9pt 常规体与次要文字色。
}

/// 按钮文字对齐方式，导航项左对齐，其余居中。
#[derive(Clone, Copy, PartialEq, Eq)]
enum TextAlign
{
    Center, // 文字在按钮内水平居中。
    Left,   // 文字靠左，左侧留 12px 内边距。
}

/// 窗口样式位：低 4 位是底色角色，其后依次是按钮风格、悬停、按下、文字角色和选中态。
const ROLE_MASK: u32 = 0xF;
const KIND_SHIFT: u32 = 4;
const KIND_MASK: u32 = 0xF << KIND_SHIFT;
const HOVER_BIT: u32 = 1 << 8;
const PRESS_BIT: u32 = 1 << 9;
const TEXT_SHIFT: u32 = 10;
const TEXT_MASK: u32 = 0x7 << TEXT_SHIFT;
const ACTIVE_BIT: u32 = 1 << 13;

/// 子类回调编号：同一窗口只挂一个同类回调，重复应用主题时原地替换。
const ID_FRAME: usize = 0x10072;
const ID_BUTTON: usize = 0x10074;
const ID_SLIDER: usize = 0x10075;
const ID_CHECK: usize = 0x10076;
const ID_COMBO: usize = 0x10077;
const ID_LABEL: usize = 0x10073;

/// 界面字体集合，按系统 DPI 以 pt 为单位建立。
pub struct Fonts
{
    pub small: nwg::Font, // 字段名与提示，9pt。
    pub title: nwg::Font, // 卡片标题，12pt 半粗体。
    pub brand: nwg::Font, // 应用名，15pt 粗体。
    pub mono: nwg::Font,  // 日志等宽字体，10pt。
}

static FONTS: OnceLock<Fonts> = OnceLock::new();

/// 建立界面字体并设为全局默认字体，返回可复用的字体集合。
/// 无入口参数；必须在 nwg::init 之后、建主窗口之前调用。
pub fn init() -> &'static Fonts
{
    let fonts = FONTS.get_or_init(|| {
        let dpi = dpi();
        Fonts {
            small: build_font("Microsoft YaHei UI", 9.0, 400, dpi),
            title: build_font("Microsoft YaHei UI", 12.0, 600, dpi),
            brand: build_font("Microsoft YaHei UI", 15.0, 700, dpi),
            mono: build_font("Consolas", 10.0, 400, dpi),
        }
    });
    // 全局默认字体单独建一份：Fonts 里的句柄要留给标题和品牌标签，不能移走。
    let global = build_font("Microsoft YaHei UI", 10.0, 400, dpi());
    nwg::Font::set_global_default(Some(global));
    fonts
}

/// 返回已建立的字体集合；未调用 init 时先建立。
pub fn fonts() -> &'static Fonts
{
    FONTS.get_or_init(|| {
        let dpi = dpi();
        Fonts {
            small: build_font("Microsoft YaHei UI", 9.0, 400, dpi),
            title: build_font("Microsoft YaHei UI", 12.0, 600, dpi),
            brand: build_font("Microsoft YaHei UI", 15.0, 700, dpi),
            mono: build_font("Consolas", 10.0, 400, dpi),
        }
    })
}

/// 返回系统 DPI 相对 96 的缩放倍数，用于圆角和滑块尺寸。
pub fn scale() -> f32
{
    dpi() as f32 / 96.0
}

/// 把 frame 标成圆角卡片，无返回值。
pub fn card(frame: &nwg::Frame)
{
    set_role(&frame.handle, Role::Card);
}

/// 把 frame 标成页面底色，无返回值。
pub fn page(frame: &nwg::Frame)
{
    set_role(&frame.handle, Role::Page);
}

/// 把 frame 标成导航底色，无返回值。
pub fn nav(frame: &nwg::Frame)
{
    set_role(&frame.handle, Role::Nav);
}

/// 把 frame 标成状态栏底色，无返回值。
pub fn status(frame: &nwg::Frame)
{
    set_role(&frame.handle, Role::Status);
}

/// 设置按钮外观风格，无返回值。
pub fn button(button: &nwg::Button, kind: ButtonKind)
{
    let Some(hwnd) = button.handle.hwnd() else
    {
        return;
    };
    let word = style_word(hwnd);
    set_style_word(hwnd, (word & !KIND_MASK) | ((kind as u32) << KIND_SHIFT));
    unsafe { InvalidateRect(hwnd, std::ptr::null(), 1); }
}

/// 设置标签的文字颜色与字体角色，无返回值。
pub fn text(label: &nwg::Label, role: TextRole)
{
    let Some(hwnd) = label.handle.hwnd() else
    {
        return;
    };
    let word = style_word(hwnd);
    set_style_word(hwnd, (word & !TEXT_MASK) | ((role as u32) << TEXT_SHIFT));
    unsafe { InvalidateRect(hwnd, std::ptr::null(), 1); }
}

/// 设置导航项或标签页的选中态，无返回值。
pub fn set_active(button: &nwg::Button, active: bool)
{
    let Some(hwnd) = button.handle.hwnd() else
    {
        return;
    };
    let word = style_word(hwnd);
    let next = if active { word | ACTIVE_BIT } else { word & !ACTIVE_BIT };
    set_style_word(hwnd, next);
    unsafe { InvalidateRect(hwnd, std::ptr::null(), 0); }
}

/// 按静态配色重刷整棵控件树：设置根窗口角色、挂绘制回调并重绘。
/// 参数 window 是主窗口，palette 是当前静态配色；无返回值。
pub fn apply_theme(window: &nwg::Window, palette: &'static Palette)
{
    let Some(hwnd) = window.handle.hwnd() else
    {
        return;
    };
    set_role(&window.handle, Role::Page);
    let context = palette as *const Palette as LPARAM;
    unsafe
    {
        SetWindowSubclass(hwnd, Some(paint_frame), ID_FRAME, context as usize);
        EnumChildWindows(hwnd, Some(classify_child), context);
        RedrawWindow(
            hwnd,
            std::ptr::null(),
            std::ptr::null_mut(),
            RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN,
        );
    }
}

/// 按窗口类名选择绘制方式；返回 1 继续枚举子窗口。
/// 参数 hwnd 是当前子窗口，context 指向静态配色。
unsafe extern "system" fn classify_child(hwnd: HWND, context: LPARAM) -> BOOL
{
    let palette = unsafe { &*(context as *const Palette) };
    let mut class = [0u16; 64];
    let count = unsafe { GetClassNameW(hwnd, class.as_mut_ptr(), class.len() as i32) } as usize;
    let name = &class[..count];
    // 业务条件：NWG 的布局容器统一走卡片/页面绘制。
    if class_eq(name, "NWG_FRAME")
    {
        let style = unsafe { GetWindowLongW(hwnd, GWL_STYLE) } as u32;
        // 业务条件：容器还没裁剪子窗口时补上，避免擦背景盖住子控件。
        if style & WS_CLIPCHILDREN == 0
        {
            unsafe { SetWindowLongW(hwnd, GWL_STYLE, (style | WS_CLIPCHILDREN) as i32); }
        }
        unsafe { SetWindowSubclass(hwnd, Some(paint_frame), ID_FRAME, context as usize); }
    }
    // 业务条件：只有普通按钮自绘，复选框和单选按钮保留系统外观。
    else if class_eq(name, "BUTTON")
    {
        let style = unsafe { GetWindowLongW(hwnd, GWL_STYLE) } as u32;
        let kind = style & 0xF;
        // 业务条件：BS_PUSHBUTTON=0、BS_DEFPUSHBUTTON=1 才是可自绘的普通按钮。
        if kind == 0 || kind == 1
        {
            unsafe { SetWindowSubclass(hwnd, Some(paint_button), ID_BUTTON, context as usize); }
        }
        // 业务条件：复选框和单选按钮自绘，去掉系统浅色方块。
        else if kind == 2 || kind == 3 || kind == 4 || kind == 9
        {
            unsafe { SetWindowSubclass(hwnd, Some(paint_check), ID_CHECK, context as usize); }
        }
        else
        {
            unsafe { apply_native_theme(hwnd, palette); }
        }
    }
    // 业务条件：滑块自绘，去掉系统白条和刻度。
    else if class_eq(name, "msctls_trackbar32")
    {
        unsafe { SetWindowSubclass(hwnd, Some(paint_slider), ID_SLIDER, context as usize); }
    }
    // 业务条件：组合框自绘外框和箭头，避免系统白底。
    else if class_eq(name, "COMBOBOX")
    {
        unsafe { SetWindowSubclass(hwnd, Some(paint_combo), ID_COMBO, context as usize); }
    }
    // 业务条件：标签只按文字角色换字体，其余控件交给系统暗色主题。
    else if class_eq(name, "STATIC")
    {
        unsafe { SetWindowSubclass(hwnd, Some(paint_label), ID_LABEL, context as usize); }
        let role = (style_word(hwnd) & TEXT_MASK) >> TEXT_SHIFT;
        let font = match role
        {
            4 => Some(&fonts().title),
            5 => Some(&fonts().brand),
            6 | 7 => Some(&fonts().small),
            _ => None,
        };
        // 业务条件：只有标题、品牌和副标题需要换字体，正文沿用全局默认字体。
        if let Some(font) = font
        {
            unsafe { SendMessageW(hwnd, WM_SETFONT, font.handle as usize, 1); }
        }
    }
    else
    {
        unsafe { apply_native_theme(hwnd, palette); }
    }
    1
}

/// 给系统控件套上与明暗模式一致的视觉样式，无返回值。
unsafe fn apply_native_theme(hwnd: HWND, palette: &Palette)
{
    unsafe
    {
        let dark = palette.mode.is_dark();
        // 业务条件：系统提供暗色接口时先允许该窗口使用暗色。
        if let Some((allow, _, _)) = crate::win32::dark_mode_functions()
        {
            allow(hwnd, i32::from(dark));
        }
        let mut class = [0u16; 32];
        let count = GetClassNameW(hwnd, class.as_mut_ptr(), class.len() as i32) as usize;
        // 业务条件：组合框用 CFD 暗色主题，其余控件用 Explorer 暗色主题。
        let combo = class_eq(&class[..count], "COMBOBOX");
        let theme = if dark && combo {
            "DarkMode_CFD"
        } else if dark {
            "DarkMode_Explorer"
        } else {
            "Explorer"
        };
        let wide: Vec<u16> = theme.encode_utf16().chain(std::iter::once(0)).collect();
        SetWindowTheme(hwnd, wide.as_ptr(), std::ptr::null());
    }
}

/// 绘制容器底色与圆角卡片；返回 1 表示背景已处理。
unsafe extern "system" fn paint_frame(
    hwnd: HWND,
    message: UINT,
    w: WPARAM,
    l: LPARAM,
    id: usize,
    data: usize,
) -> isize
{
    let palette = unsafe { &*(data as *const Palette) };
    unsafe
    {
        match message
        {
            WM_ERASEBKGND =>
            {
                draw_frame(hwnd, w as HDC, palette);
                return 1;
            }
            WM_PRINTCLIENT =>
            {
                draw_frame(hwnd, w as HDC, palette);
                return 0;
            }
            WM_CTLCOLORSTATIC | WM_CTLCOLORBTN | WM_CTLCOLOREDIT | WM_CTLCOLORLISTBOX =>
            {
                let child = l as HWND;
                let surface = child_surface(child, hwnd, palette);
                let color = text_color(child, palette);
                SetTextColor(w as HDC, color.to_colorref());
                SetBkColor(w as HDC, surface.to_colorref());
                SetDCBrushColor(w as HDC, surface.to_colorref());
                return GetStockObject(DC_BRUSH as i32) as isize;
            }
            WM_NCDESTROY =>
            {
                RemoveWindowSubclass(hwnd, Some(paint_frame), id);
            }
            _ => {}
        }
        DefSubclassProc(hwnd, message, w, l)
    }
}

/// 绘制按钮的圆角底与文字；返回 0 表示绘制完成。
unsafe extern "system" fn paint_button(
    hwnd: HWND,
    message: UINT,
    w: WPARAM,
    l: LPARAM,
    id: usize,
    data: usize,
) -> isize
{
    let palette = unsafe { &*(data as *const Palette) };
    unsafe
    {
        match message
        {
            WM_ERASEBKGND => return 1,
            WM_PAINT =>
            {
                let mut paint = PAINTSTRUCT::default();
                let hdc = BeginPaint(hwnd, &mut paint);
                draw_button(hwnd, hdc, palette);
                EndPaint(hwnd, &paint);
                return 0;
            }
            WM_PRINTCLIENT =>
            {
                draw_button(hwnd, w as HDC, palette);
                return 0;
            }
            WM_MOUSEMOVE =>
            {
                // 业务条件：第一次进入时启动离开跟踪，之后只重绘。
                if style_word(hwnd) & HOVER_BIT == 0
                {
                    set_style_word(hwnd, style_word(hwnd) | HOVER_BIT);
                    track_leave(hwnd);
                }
                InvalidateRect(hwnd, std::ptr::null(), 0);
            }
            WM_MOUSELEAVE =>
            {
                set_style_word(hwnd, style_word(hwnd) & !HOVER_BIT);
                InvalidateRect(hwnd, std::ptr::null(), 0);
            }
            WM_LBUTTONDOWN | WM_LBUTTONDBLCLK =>
            {
                set_style_word(hwnd, style_word(hwnd) | PRESS_BIT);
                InvalidateRect(hwnd, std::ptr::null(), 0);
            }
            WM_LBUTTONUP =>
            {
                set_style_word(hwnd, style_word(hwnd) & !PRESS_BIT);
                InvalidateRect(hwnd, std::ptr::null(), 0);
            }
            WM_ENABLE | WM_SETFOCUS | WM_KILLFOCUS =>
            {
                InvalidateRect(hwnd, std::ptr::null(), 0);
            }
            WM_NCDESTROY =>
            {
                RemoveWindowSubclass(hwnd, Some(paint_button), id);
            }
            _ => {}
        }
        DefSubclassProc(hwnd, message, w, l)
    }
}

/// 绘制滑块的轨道、已填充段和圆形滑块；返回 0 表示绘制完成。
unsafe extern "system" fn paint_slider(
    hwnd: HWND,
    message: UINT,
    w: WPARAM,
    l: LPARAM,
    id: usize,
    data: usize,
) -> isize
{
    let palette = unsafe { &*(data as *const Palette) };
    unsafe
    {
        match message
        {
            WM_ERASEBKGND => return 1,
            WM_PAINT =>
            {
                let mut paint = PAINTSTRUCT::default();
                let hdc = BeginPaint(hwnd, &mut paint);
                draw_slider(hwnd, hdc, palette);
                EndPaint(hwnd, &paint);
                return 0;
            }
            WM_PRINTCLIENT =>
            {
                draw_slider(hwnd, w as HDC, palette);
                return 0;
            }
            WM_MOUSEMOVE =>
            {
                // 业务条件：第一次进入时启动离开跟踪，之后只重绘。
                if style_word(hwnd) & HOVER_BIT == 0
                {
                    set_style_word(hwnd, style_word(hwnd) | HOVER_BIT);
                    track_leave(hwnd);
                }
                InvalidateRect(hwnd, std::ptr::null(), 0);
            }
            WM_MOUSELEAVE =>
            {
                set_style_word(hwnd, style_word(hwnd) & !HOVER_BIT);
                InvalidateRect(hwnd, std::ptr::null(), 0);
            }
            WM_NCDESTROY =>
            {
                RemoveWindowSubclass(hwnd, Some(paint_slider), id);
            }
            _ => {}
        }
        DefSubclassProc(hwnd, message, w, l)
    }
}

/// 绘制标签的非客户区：NWG 标签上下留白属于 NC 区，不画会露出系统白底。
unsafe extern "system" fn paint_label(
    hwnd: HWND,
    message: UINT,
    w: WPARAM,
    l: LPARAM,
    id: usize,
    data: usize,
) -> isize
{
    let palette = unsafe { &*(data as *const Palette) };
    unsafe
    {
        match message
        {
            WM_NCPAINT =>
            {
                let dc = GetWindowDC(hwnd);
                // 业务条件：取不到窗口 DC 时交给系统默认处理。
                if !dc.is_null()
                {
                    let mut bounds = RECT::default();
                    let mut client = RECT::default();
                    let mut origin = POINT::default();
                    GetWindowRect(hwnd, &mut bounds);
                    GetClientRect(hwnd, &mut client);
                    ClientToScreen(hwnd, &mut origin);
                    OffsetRect(&mut client, origin.x - bounds.left, origin.y - bounds.top);
                    OffsetRect(&mut bounds, -bounds.left, -bounds.top);
                    ExcludeClipRect(dc, client.left, client.top, client.right, client.bottom);
                    let surface = surface_of(GetParent(hwnd), palette);
                    SetDCBrushColor(dc, surface.to_colorref());
                    FillRect(dc, &bounds, GetStockObject(DC_BRUSH as i32) as HBRUSH);
                    ReleaseDC(hwnd, dc);
                }
                return 0;
            }
            WM_NCDESTROY =>
            {
                RemoveWindowSubclass(hwnd, Some(paint_label), id);
            }
            _ => {}
        }
        DefSubclassProc(hwnd, message, w, l)
    }
}

/// 绘制组合框外框、选中文字和下拉箭头；返回 0 表示绘制完成。
unsafe extern "system" fn paint_combo(
    hwnd: HWND,
    message: UINT,
    w: WPARAM,
    l: LPARAM,
    id: usize,
    data: usize,
) -> isize
{
    let palette = unsafe { &*(data as *const Palette) };
    unsafe
    {
        match message
        {
            WM_ERASEBKGND => return 1,
            WM_PAINT =>
            {
                let mut paint = PAINTSTRUCT::default();
                let hdc = BeginPaint(hwnd, &mut paint);
                draw_combo(hwnd, hdc, palette);
                EndPaint(hwnd, &paint);
                return 0;
            }
            WM_PRINTCLIENT =>
            {
                draw_combo(hwnd, w as HDC, palette);
                return 0;
            }
            WM_CTLCOLORLISTBOX =>
            {
                SetTextColor(w as HDC, palette.text.to_colorref());
                SetBkColor(w as HDC, palette.elevated.to_colorref());
                SetDCBrushColor(w as HDC, palette.elevated.to_colorref());
                return GetStockObject(DC_BRUSH as i32) as isize;
            }
            WM_SETFOCUS | WM_KILLFOCUS | WM_ENABLE =>
            {
                InvalidateRect(hwnd, std::ptr::null(), 0);
            }
            WM_NCDESTROY =>
            {
                RemoveWindowSubclass(hwnd, Some(paint_combo), id);
            }
            _ => {}
        }
        DefSubclassProc(hwnd, message, w, l)
    }
}

/// 画组合框的圆角底、当前选项文字和右侧箭头。
unsafe fn draw_combo(hwnd: HWND, hdc: HDC, palette: &Palette)
{
    unsafe
    {
        let mut rect = RECT::default();
        GetClientRect(hwnd, &mut rect);
        // 业务条件：窗口还没有客户区时不需要绘制。
        if rect.right <= 0 || rect.bottom <= 0
        {
            return;
        }
        let surface = surface_of(GetParent(hwnd), palette);
        fill(hdc, &rect, surface);
        let focused = GetFocus() == hwnd;
        let border = if focused { palette.accent } else { palette.border };
        round_rect(hdc, &rect, (6.0 * scale()).round() as i32, palette.elevated, Some(border));
        let arrow_width = (22.0 * scale()).round() as i32;
        let text = window_text(hwnd);
        // 业务条件：有选中文字时画在箭头左侧，空选项只画箭头。
        if !text.is_empty()
        {
            let mut area = rect;
            area.left += (8.0 * scale()).round() as i32;
            area.right -= arrow_width;
            draw_text(hwnd, hdc, &text, &area, palette.text, TextAlign::Left, 0);
        }
        let center_x = rect.right - arrow_width / 2;
        let center_y = (rect.top + rect.bottom) / 2;
        let half = (4.0 * scale()).round() as i32;
        let pen = CreatePen(PS_SOLID as i32, 1, palette.muted.to_colorref());
        let previous = SelectObject(hdc, pen as HGDIOBJ);
        MoveToEx(hdc, center_x - half, center_y - half / 2, std::ptr::null_mut());
        LineTo(hdc, center_x, center_y + half / 2);
        LineTo(hdc, center_x + half, center_y - half / 2);
        SelectObject(hdc, previous);
        DeleteObject(pen as HGDIOBJ);
    }
}

/// 绘制复选框或单选按钮：自绘方框/圆点，文字跟在后面；返回 0 表示绘制完成。
unsafe extern "system" fn paint_check(
    hwnd: HWND,
    message: UINT,
    w: WPARAM,
    l: LPARAM,
    id: usize,
    data: usize,
) -> isize
{
    let palette = unsafe { &*(data as *const Palette) };
    unsafe
    {
        match message
        {
            WM_ERASEBKGND => return 1,
            WM_PAINT =>
            {
                let mut paint = PAINTSTRUCT::default();
                let hdc = BeginPaint(hwnd, &mut paint);
                draw_check(hwnd, hdc, palette);
                EndPaint(hwnd, &paint);
                return 0;
            }
            WM_PRINTCLIENT =>
            {
                draw_check(hwnd, w as HDC, palette);
                return 0;
            }
            WM_LBUTTONUP | WM_ENABLE | WM_SETFOCUS | WM_KILLFOCUS =>
            {
                InvalidateRect(hwnd, std::ptr::null(), 0);
            }
            WM_NCDESTROY =>
            {
                RemoveWindowSubclass(hwnd, Some(paint_check), id);
            }
            _ => {}
        }
        DefSubclassProc(hwnd, message, w, l)
    }
}

/// 画复选框方框或单选圆点，再画右侧文字。
unsafe fn draw_check(hwnd: HWND, hdc: HDC, palette: &Palette)
{
    unsafe
    {
        let mut rect = RECT::default();
        GetClientRect(hwnd, &mut rect);
        // 业务条件：窗口还没有客户区时不需要绘制。
        if rect.right <= 0 || rect.bottom <= 0
        {
            return;
        }
        let surface = surface_of(GetParent(hwnd), palette);
        fill(hdc, &rect, surface);
        let style = GetWindowLongW(hwnd, GWL_STYLE) as u32;
        let kind = style & 0xF;
        // 业务条件：BS_RADIOBUTTON=4、BS_AUTORADIOBUTTON=9 画圆形。
        let radio = kind == 4 || kind == 9;
        let checked = SendMessageW(hwnd, BM_GETCHECK, 0, 0) == 1;
        let enabled = IsWindowEnabled(hwnd) != 0;
        let size = (16.0 * scale()).round() as i32;
        let left = (2.0 * scale()).round() as i32;
        let top = (rect.bottom - size) / 2;
        let box_rect = RECT {
            left,
            right: left + size,
            top,
            bottom: top + size,
        };
        let accent = if enabled { palette.accent } else { palette.faint };
        // 业务条件：单选按钮画圆环，选中时再画实心圆点。
        if radio
        {
            let brush = CreateSolidBrush(surface.to_colorref());
            let ring = if checked { accent } else { palette.border };
            let pen = CreatePen(PS_SOLID as i32, 1, ring.to_colorref());
            let previous_brush = SelectObject(hdc, brush as HGDIOBJ);
            let previous_pen = SelectObject(hdc, pen as HGDIOBJ);
            Ellipse(hdc, box_rect.left, box_rect.top, box_rect.right, box_rect.bottom);
            // 业务条件：只有选中态才画内部圆点。
            if checked
            {
                let inset = size / 4;
                let dot = RECT {
                    left: left + inset,
                    right: left + size - inset,
                    top: top + inset,
                    bottom: top + size - inset,
                };
                let dot_brush = CreateSolidBrush(accent.to_colorref());
                let dot_pen = CreatePen(PS_NULL as i32, 0, 0);
                let old_brush = SelectObject(hdc, dot_brush as HGDIOBJ);
                let old_pen = SelectObject(hdc, dot_pen as HGDIOBJ);
                Ellipse(hdc, dot.left, dot.top, dot.right, dot.bottom);
                SelectObject(hdc, old_brush);
                SelectObject(hdc, old_pen);
                DeleteObject(dot_brush as HGDIOBJ);
                DeleteObject(dot_pen as HGDIOBJ);
            }
            SelectObject(hdc, previous_brush);
            SelectObject(hdc, previous_pen);
            DeleteObject(brush as HGDIOBJ);
            DeleteObject(pen as HGDIOBJ);
        }
        else
        {
            let fill_color = if checked { accent } else { palette.elevated };
            let border = if checked { accent } else { palette.border };
            round_rect(hdc, &box_rect, (4.0 * scale()).round() as i32, fill_color, Some(border));
            // 业务条件：只有选中态才画对勾。
            if checked
            {
                let width = (2.0 * scale()).round().max(1.0) as i32;
                let pen = CreatePen(PS_SOLID as i32, width, palette.accent_fg.to_colorref());
                let previous = SelectObject(hdc, pen as HGDIOBJ);
                MoveToEx(hdc, left + size * 3 / 10, top + size / 2, std::ptr::null_mut());
                LineTo(hdc, left + size * 45 / 100, top + size * 7 / 10);
                LineTo(hdc, left + size * 72 / 100, top + size * 3 / 10);
                SelectObject(hdc, previous);
                DeleteObject(pen as HGDIOBJ);
            }
        }
        let text = window_text(hwnd);
        // 业务条件：空文字只画方框，不调用 DrawText。
        if !text.is_empty()
        {
            let color = if enabled { palette.text } else { palette.faint };
            let pad = left + size + (8.0 * scale()).round() as i32;
            draw_text(hwnd, hdc, &text, &rect, color, TextAlign::Left, pad);
        }
    }
}

/// 画容器背景：卡片带圆角、描边、顶部高光和底部落影。
unsafe fn draw_frame(hwnd: HWND, hdc: HDC, palette: &Palette)
{
    unsafe
    {
        let mut rect = RECT::default();
        GetClientRect(hwnd, &mut rect);
        // 业务条件：窗口还没有客户区时不需要绘制。
        if rect.right <= 0 || rect.bottom <= 0
        {
            return;
        }
        let parent_surface = surface_of(GetParent(hwnd), palette);
        fill(hdc, &rect, parent_surface);
        match own_role(hwnd)
        {
            Some(Role::Card) =>
            {
                let radius = (12.0 * scale()).round() as i32;
                round_rect(hdc, &rect, radius, palette.card, Some(palette.border));
                // 业务条件：卡片足够宽时补内高光和落影，小卡片不画以免线头露出圆角。
                if rect.right > radius * 2 + 8 && rect.bottom > 24
                {
                    line(hdc, rect.left + radius, rect.top + 1, rect.right - radius, rect.top + 1, palette.elevated);
                    line(hdc, rect.left + radius, rect.bottom - 2, rect.right - radius, rect.bottom - 2, palette.shadow);
                }
            }
            Some(Role::Page) => fill(hdc, &rect, palette.bg),
            Some(Role::Nav) => fill(hdc, &rect, palette.nav_bg),
            Some(Role::Status) => fill(hdc, &rect, palette.status_bg),
            Some(Role::Elevated) => fill(hdc, &rect, palette.elevated),
            None => {}
        }
    }
}

/// 画按钮：先铺父容器底色，再按风格和状态画圆角底与文字。
unsafe fn draw_button(hwnd: HWND, hdc: HDC, palette: &Palette)
{
    unsafe
    {
        let mut rect = RECT::default();
        GetClientRect(hwnd, &mut rect);
        // 业务条件：窗口还没有客户区时不需要绘制。
        if rect.right <= 0 || rect.bottom <= 0
        {
            return;
        }
        let surface = surface_of(GetParent(hwnd), palette);
        fill(hdc, &rect, surface);
        let word = style_word(hwnd);
        let kind = button_kind(word);
        let hover = word & HOVER_BIT != 0;
        let press = word & PRESS_BIT != 0;
        let active = word & ACTIVE_BIT != 0;
        let enabled = IsWindowEnabled(hwnd) != 0;
        let (background, foreground, border, align) =
            button_colors(palette, kind, enabled, hover, press, active);
        let radius = (8.0 * scale()).round() as i32;
        // 业务条件：subtle 和导航常态没有底色，只画文字。
        if let Some(background) = background
        {
            round_rect(hdc, &rect, radius, background, border);
        }
        let text = window_text(hwnd);
        // 业务条件：空文字按钮只画底色，不调用 DrawText。
        if !text.is_empty()
        {
            draw_text(hwnd, hdc, &text, &rect, foreground, align, (12.0 * scale()).round() as i32);
        }
    }
}

/// 画滑块：轨道用抬高色，已填充段和滑块用强调色。
unsafe fn draw_slider(hwnd: HWND, hdc: HDC, palette: &Palette)
{
    unsafe
    {
        let mut rect = RECT::default();
        GetClientRect(hwnd, &mut rect);
        // 业务条件：窗口还没有客户区时不需要绘制。
        if rect.right <= 0 || rect.bottom <= 0
        {
            return;
        }
        let surface = surface_of(GetParent(hwnd), palette);
        fill(hdc, &rect, surface);
        let mut channel = RECT::default();
        let mut thumb = RECT::default();
        SendMessageW(hwnd, TBM_GETCHANNELRECT, 0, &mut channel as *mut RECT as LPARAM);
        SendMessageW(hwnd, TBM_GETTHUMBRECT, 0, &mut thumb as *mut RECT as LPARAM);
        // 业务条件：系统还没算出轨道范围时不画，避免除以零。
        if channel.right <= channel.left
        {
            return;
        }
        let center_y = (channel.top + channel.bottom) / 2;
        let track_height = (4.0 * scale()).round().max(3.0) as i32;
        let track = RECT {
            left: channel.left,
            right: channel.right,
            top: center_y - track_height / 2,
            bottom: center_y + track_height / 2 + 1,
        };
        round_rect(hdc, &track, track_height / 2, palette.elevated, None);
        let center_x = (thumb.left + thumb.right) / 2;
        // 业务条件：滑块不在最左端时才画已填充段。
        if center_x > channel.left
        {
            let filled = RECT {
                left: channel.left,
                right: center_x,
                top: track.top,
                bottom: track.bottom,
            };
            round_rect(hdc, &filled, track_height / 2, palette.accent, None);
        }
        let size = (14.0 * scale()).round().max(10.0) as i32;
        let thumb_rect = RECT {
            left: center_x - size / 2,
            right: center_x + size / 2 + 1,
            top: center_y - size / 2,
            bottom: center_y + size / 2 + 1,
        };
        let color = if style_word(hwnd) & HOVER_BIT != 0 { palette.accent_hover } else { palette.accent };
        round_rect(hdc, &thumb_rect, size / 2, color, None);
    }
}

/// 按风格、状态和可用性返回按钮的底色、文字色、描边色与对齐方式。
fn button_colors(
    palette: &Palette,
    kind: ButtonKind,
    enabled: bool,
    hover: bool,
    press: bool,
    active: bool,
) -> (Option<Rgb>, Rgb, Option<Rgb>, TextAlign)
{
    // 业务条件：禁用态统一无底色、弱文字，和风格无关。
    if !enabled
    {
        return (None, palette.faint, None, align_of(kind));
    }
    match kind
    {
        ButtonKind::Primary =>
        {
            let background = if press {
                palette.accent_press
            } else if hover {
                palette.accent_hover
            } else {
                palette.accent
            };
            (Some(background), palette.accent_fg, None, TextAlign::Center)
        }
        ButtonKind::Danger =>
        {
            // 业务条件：悬停或按下时换成实心危险色，文字改用 on_danger。
            if hover || press
            {
                (Some(palette.status().danger), palette.status().on_danger, Some(palette.status().danger), TextAlign::Center)
            }
            else
            {
                (Some(palette.status().danger_soft), palette.status().danger, Some(palette.status().danger_soft), TextAlign::Center)
            }
        }
        ButtonKind::Subtle =>
        {
            // 业务条件：悬停或按下才出现抬高底色，常态与父容器同色。
            if hover || press
            {
                (Some(palette.elevated), palette.text, None, TextAlign::Center)
            }
            else
            {
                (None, palette.text, None, TextAlign::Center)
            }
        }
        ButtonKind::Nav =>
        {
            // 业务条件：选中项固定用导航选中底色，悬停只影响未选中项。
            if active
            {
                (Some(palette.nav_active), palette.text, None, TextAlign::Left)
            }
            else if hover
            {
                (Some(palette.nav_active), palette.text, None, TextAlign::Left)
            }
            else
            {
                (None, palette.muted, None, TextAlign::Left)
            }
        }
        ButtonKind::Tab =>
        {
            // 业务条件：选中标签用强调色实心，未选中只显示次要文字。
            if active
            {
                (Some(palette.accent), palette.accent_fg, None, TextAlign::Center)
            }
            else if hover
            {
                (Some(palette.elevated), palette.text, None, TextAlign::Center)
            }
            else
            {
                (None, palette.muted, None, TextAlign::Center)
            }
        }
        ButtonKind::Ghost =>
        {
            // 业务条件：悬停提亮到描边色，按下回落到弱描边色。
            let background = if press {
                palette.border_soft
            } else if hover {
                palette.border
            } else {
                palette.elevated
            };
            let border = if press { palette.border_soft } else { palette.border };
            (Some(background), palette.text, Some(border), TextAlign::Center)
        }
    }
}

/// 返回按钮风格对应的文字对齐方式。
fn align_of(kind: ButtonKind) -> TextAlign
{
    match kind
    {
        ButtonKind::Nav => TextAlign::Left,
        _ => TextAlign::Center,
    }
}

/// 读取窗口样式位中的按钮风格。
fn button_kind(word: u32) -> ButtonKind
{
    match (word & KIND_MASK) >> KIND_SHIFT
    {
        1 => ButtonKind::Primary,
        2 => ButtonKind::Subtle,
        3 => ButtonKind::Danger,
        4 => ButtonKind::Nav,
        5 => ButtonKind::Tab,
        _ => ButtonKind::Ghost,
    }
}

/// 返回控件所在容器应使用的底色。
fn surface_of(hwnd: HWND, palette: &Palette) -> Rgb
{
    match role_of(hwnd)
    {
        Some(Role::Page) => palette.bg,
        Some(Role::Card) => palette.card,
        Some(Role::Nav) => palette.nav_bg,
        Some(Role::Status) => palette.status_bg,
        Some(Role::Elevated) => palette.elevated,
        None => palette.panel,
    }
}

/// 输入类控件用抬高底色，其余控件跟随父容器。
fn child_surface(child: HWND, parent: HWND, palette: &Palette) -> Rgb
{
    let mut class = [0u16; 32];
    let count = unsafe { GetClassNameW(child, class.as_mut_ptr(), class.len() as i32) } as usize;
    let name = &class[..count];
    // 业务条件：EDIT、COMBOBOX、LISTBOX 是输入面，统一用抬高底色。
    if class_eq(name, "EDIT") || class_eq(name, "COMBOBOX") || class_eq(name, "LISTBOX")
    {
        palette.elevated
    }
    else
    {
        surface_of(parent, palette)
    }
}

/// 按文字角色返回标签前景色，禁用时统一用弱文字色。
fn text_color(hwnd: HWND, palette: &Palette) -> Rgb
{
    // 业务条件：禁用的标签不跟随角色取色，统一弱化。
    if unsafe { IsWindowEnabled(hwnd) } == 0
    {
        return palette.faint;
    }
    match (style_word(hwnd) & TEXT_MASK) >> TEXT_SHIFT
    {
        1 => palette.muted,
        2 => palette.faint,
        3 => palette.accent_text,
        7 => palette.muted,
        _ => palette.text,
    }
}

/// 从窗口自身向上找最近一个已标记的底色角色。
fn role_of(hwnd: HWND) -> Option<Role>
{
    let mut current = hwnd;
    while !current.is_null()
    {
        // 业务条件：当前窗口自己标了角色就直接返回。
        if let Some(role) = own_role(current)
        {
            return Some(role);
        }
        current = unsafe { GetParent(current) };
    }
    None
}

/// 只读取窗口自身的底色角色，不向上继承。
fn own_role(hwnd: HWND) -> Option<Role>
{
    match style_word(hwnd) & ROLE_MASK
    {
        1 => Some(Role::Page),
        2 => Some(Role::Card),
        3 => Some(Role::Nav),
        4 => Some(Role::Status),
        5 => Some(Role::Elevated),
        _ => None,
    }
}

/// 设置窗口的底色角色，保留其他样式位。
fn set_role(handle: &nwg::ControlHandle, role: Role)
{
    let Some(hwnd) = handle.hwnd() else
    {
        return;
    };
    let word = style_word(hwnd);
    set_style_word(hwnd, (word & !ROLE_MASK) | role as u32);
    unsafe { InvalidateRect(hwnd, std::ptr::null(), 1); }
}

/// 读取窗口样式位，未标记时为 0。
fn style_word(hwnd: HWND) -> u32
{
    unsafe { GetPropW(hwnd, style_prop().as_ptr()) as usize as u32 }
}

/// 写入窗口样式位；写 0 会移除属性。
fn set_style_word(hwnd: HWND, word: u32)
{
    unsafe { SetPropW(hwnd, style_prop().as_ptr(), word as usize as *mut _); }
}

/// 返回样式属性名的 UTF-16 缓存。
fn style_prop() -> &'static [u16]
{
    static NAME: OnceLock<Vec<u16>> = OnceLock::new();
    NAME.get_or_init(|| "JOYTOOL_STYLE\0".encode_utf16().collect())
}

/// 请求鼠标离开通知，用于恢复按钮和滑块的常态。
unsafe fn track_leave(hwnd: HWND)
{
    unsafe
    {
        let mut track = TRACKMOUSEEVENT {
            cbSize: std::mem::size_of::<TRACKMOUSEEVENT>() as u32,
            dwFlags: TME_LEAVE,
            hwndTrack: hwnd,
            dwHoverTime: 0,
        };
        TrackMouseEvent(&mut track);
    }
}

/// 读取控件当前文字，失败时返回空串。
unsafe fn window_text(hwnd: HWND) -> String
{
    unsafe
    {
        let length = GetWindowTextLengthW(hwnd);
        let mut buffer = vec![0u16; length as usize + 1];
        let copied = GetWindowTextW(hwnd, buffer.as_mut_ptr(), buffer.len() as i32);
        buffer.truncate(copied.max(0) as usize);
        String::from_utf16_lossy(&buffer)
    }
}

/// 用控件当前字体画单行文字。
unsafe fn draw_text(
    hwnd: HWND,
    hdc: HDC,
    text: &str,
    rect: &RECT,
    color: Rgb,
    align: TextAlign,
    pad_left: i32,
)
{
    unsafe
    {
        SetBkMode(hdc, TRANSPARENT as i32);
        SetTextColor(hdc, color.to_colorref());
        let font = SendMessageW(hwnd, WM_GETFONT, 0, 0) as HFONT;
        let previous = if font.is_null() {
            std::ptr::null_mut()
        } else {
            SelectObject(hdc, font as HGDIOBJ)
        };
        let mut wide: Vec<u16> = text.encode_utf16().collect();
        let mut area = *rect;
        let mut flags = 0x4 | 0x20 | 0x800; // DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX
        match align
        {
            TextAlign::Center => flags |= 0x1, // DT_CENTER
            TextAlign::Left =>
            {
                area.left += pad_left;
            }
        }
        DrawTextW(hdc, wide.as_mut_ptr(), wide.len() as i32, &mut area, flags);
        // 业务条件：取到字体时才需要恢复原字体。
        if !previous.is_null()
        {
            SelectObject(hdc, previous);
        }
    }
}

/// 用纯色填充矩形。
unsafe fn fill(hdc: HDC, rect: &RECT, color: Rgb)
{
    unsafe
    {
        SetDCBrushColor(hdc, color.to_colorref());
        FillRect(hdc, rect, GetStockObject(DC_BRUSH as i32) as HBRUSH);
    }
}

/// 画圆角矩形，可选 1px 描边。
unsafe fn round_rect(hdc: HDC, rect: &RECT, radius: i32, fill_color: Rgb, border: Option<Rgb>)
{
    unsafe
    {
        let brush = CreateSolidBrush(fill_color.to_colorref());
        let pen = match border
        {
            Some(color) => CreatePen(PS_SOLID as i32, 1, color.to_colorref()),
            None => CreatePen(PS_NULL as i32, 0, 0),
        };
        let previous_brush = SelectObject(hdc, brush as HGDIOBJ);
        let previous_pen = SelectObject(hdc, pen as HGDIOBJ);
        RoundRect(hdc, rect.left, rect.top, rect.right - 1, rect.bottom - 1, radius * 2, radius * 2);
        SelectObject(hdc, previous_brush);
        SelectObject(hdc, previous_pen);
        DeleteObject(brush as HGDIOBJ);
        DeleteObject(pen as HGDIOBJ);
    }
}

/// 画 1px 直线，用于卡片内高光和落影。
unsafe fn line(hdc: HDC, x1: i32, y1: i32, x2: i32, y2: i32, color: Rgb)
{
    unsafe
    {
        let pen = CreatePen(PS_SOLID as i32, 1, color.to_colorref());
        let previous = SelectObject(hdc, pen as HGDIOBJ);
        MoveToEx(hdc, x1, y1, std::ptr::null_mut());
        LineTo(hdc, x2, y2);
        SelectObject(hdc, previous);
        DeleteObject(pen as HGDIOBJ);
    }
}

/// 比较窗口类名与期望的 ASCII 名称。
fn class_eq(name: &[u16], expected: &str) -> bool
{
    // Windows 注册的类名大小写不统一（Button/Static/Edit），统一按 ASCII 大写比较。
    name.iter().copied().map(ascii_upper).eq(expected.encode_utf16().map(ascii_upper))
}

/// 把小写 ASCII 字母转成大写，其余字符原样返回。
fn ascii_upper(unit: u16) -> u16
{
    // 业务条件：只有 a..z 需要转换，中文和符号保持原值。
    if (b'a' as u16..=b'z' as u16).contains(&unit)
    {
        unit - (b'a' - b'A') as u16
    }
    else
    {
        unit
    }
}

/// 返回系统 DPI，最低按 96 处理。
fn dpi() -> u32
{
    static DPI: OnceLock<u32> = OnceLock::new();
    *DPI.get_or_init(|| unsafe { GetDpiForSystem() }.max(96))
}

/// 按 pt 和系统 DPI 建字体，weight 为 400 常规、600 半粗、700 粗体。
fn build_font(family: &str, points: f32, weight: u32, dpi: u32) -> nwg::Font
{
    let mut font = nwg::Font::default();
    nwg::Font::builder()
        .family(family)
        .size_absolute((points * dpi as f32 / 72.0).round().max(1.0) as u32)
        .weight(weight)
        .build(&mut font)
        .expect("创建界面字体失败");
    font
}
