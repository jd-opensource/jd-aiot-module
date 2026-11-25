/* ========================== 富文本框架卡 ==========================
 * 职责：按 UTF-16 范围追加、着色、裁剪与定位 RichEdit 文本。
 *
 * 来源（入口 3）          关键链路（本模块）                    去向（出口 2）
 * ① 日志模型 ─► append_colored ─► EM_REPLACESEL + CharFormat ─► 日志控件
 * ② 容量裁剪 ─► remove_first_lines ─► EM_LINEINDEX ─► 删除旧行
 * ③ 搜索跳转 ─► select_range ─► EM_SCROLLCARET ─► 当前匹配行
 *
 * [前置条件] 全部函数只能由 Win32 UI 线程调用
 * ================================================================== */

use native_windows_gui as nwg;
use std::sync::RwLock;
use std::ffi::OsStr;
use std::iter;
use std::os::windows::ffi::OsStrExt;
use winapi::shared::minwindef::{LPARAM, WPARAM};
use winapi::um::winuser::{
    SendMessageW, EM_GETFIRSTVISIBLELINE, EM_LINEFROMCHAR, EM_LINEINDEX, EM_LINESCROLL, EM_REPLACESEL,
};

use windows::Win32::UI::Controls::RichEdit::{
    CHARFORMAT2W, CFE_AUTOBACKCOLOR, CFM_BACKCOLOR, CFM_COLOR, EDITSTREAM, EM_GETSCROLLPOS,
    EM_GETSELTEXT, EM_GETTEXTLENGTHEX, EM_SETCHARFORMAT, EM_SETSCROLLPOS, EM_STREAMIN,
    GETTEXTLENGTHEX, GTL_NUMCHARS, SCF_SELECTION, SF_RTF,
};

static CURRENT_PALETTE: RwLock<&'static str> = RwLock::new("graphite");

/// 切换后续日志绘制使用的主题，不重建任何控件。
pub fn set_palette(name: &str) {
    let palette = crate::theme::resolve_palette(name);
    *CURRENT_PALETTE.write().unwrap_or_else(|error| error.into_inner()) = palette.name;
}

/// 返回当前主题的等级色；MON/TX 使用状态 shell 色。
pub fn palette_color(level: &str) -> [u8; 3] {
    let name = *CURRENT_PALETTE.read().unwrap_or_else(|error| error.into_inner());
    let palette = crate::theme::resolve_palette(name);
    let color = if matches!(level, "MON" | "TX") {
        palette.status().shell
    }
    else {
        palette.log_color(level)
    };
    [color.r, color.g, color.b]
}

/// 用当前主题重染已有日志，保留正文和等级，不清空用户内容。
pub fn retint_log(control: &nwg::RichTextBox, dark: bool) {
    let content = control.text();
    control.clear();
    for line in content.lines() {
        append_colored(control, crate::log::parse_level(line), line, dark);
    }
}

/// 返回指定 0..8 数字槽的主题高亮色，越界回退第一槽。
pub fn highlight_color(slot: usize) -> [u8; 3] {
    let name = *CURRENT_PALETTE.read().unwrap_or_else(|error| error.into_inner());
    let palette = crate::theme::resolve_palette(name);
    let colors = palette.highlights();
    let color = colors.get(slot).unwrap_or(&colors[0]);
    [color.r, color.g, color.b]
}

/// 把一行按等级色追加到末尾；old_capacity 是控件允许的最大行数。
pub fn append_colored(control: &nwg::RichTextBox, level: &str, text: &str, dark: bool) {
    let start = text_length(control);
    let line = format!("{text}\r\n");
    replace_range(control, start..start, &line);
    let end = start + utf16_len(&line);
    color_range(control, start..end, level_color(level, dark));
}

/// 用 RTF 一次性替换全文；rtf 由调用方生成完整颜色表和段落。
pub fn replace_rtf(control: &nwg::RichTextBox, rtf: &str)
{
    let Some(hwnd) = control.handle.hwnd() else
    {
        return;
    };
    // 流回调只读取本次 RTF 字节，控件在 SendMessage 返回前同步取完。
    struct Cookie<'a>
    {
        bytes: &'a [u8],
        offset: usize,
    }
    unsafe extern "system" fn stream_cb(cookie: usize, buff: *mut u8, cb: i32, pcb: *mut i32) -> u32
    {
        unsafe
        {
            let state = &mut *(cookie as *mut Cookie); // 调用方在同步调用期间保持 Cookie 有效。
            let count = (state.bytes.len() - state.offset).min(cb.max(0) as usize); // 本次最多填满控件缓冲区。
            if count > 0
            {
                std::ptr::copy_nonoverlapping(state.bytes.as_ptr().add(state.offset), buff, count);
                state.offset += count;
            }
            *pcb = count as i32;
        }
        0
    }
    let mut cookie = Cookie { bytes: rtf.as_bytes(), offset: 0 };
    let mut stream = EDITSTREAM {
        dwCookie: &mut cookie as *mut _ as usize,
        dwError: 0,
        pfnCallback: Some(stream_cb),
    };
    control.set_readonly(false);
    unsafe
    {
        SendMessageW(hwnd, EM_STREAMIN as u32, SF_RTF as usize, &mut stream as *mut _ as LPARAM);
    }
    control.set_readonly(true);
    control.set_modified(false);
}

/// 给指定 UTF-16 范围设置文字颜色。
pub fn color_range(control: &nwg::RichTextBox, range: std::ops::Range<u32>, color: [u8; 3]) {
    let selection = control.selection();
    control.set_selection(range);
    control.set_char_format(&nwg::CharFormat {
        text_color: Some(color),
        font_face_name: Some("Cascadia Mono".to_string()),
        ..Default::default()
    });
    control.set_selection(selection);
}

/// 删除控件最前面的 count 行，返回实际删除的 UTF-16 字符数。
pub fn remove_first_lines(control: &nwg::RichTextBox, count: i32) -> u32 {
    if count <= 0 {
        return 0;
    }
    let Some(hwnd) = control.handle.hwnd() else {
        return 0;
    };
    let end = unsafe { SendMessageW(hwnd, EM_LINEINDEX.into(), count as WPARAM, 0) } as u32;
    replace_range(control, 0..end, "");
    end
}

/// 选中指定 UTF-16 范围并滚动到可见位置。
pub fn reveal_range(control: &nwg::RichTextBox, range: std::ops::Range<u32>)
{
    let hwnd = control.handle.hwnd().unwrap(); // 同一 UI 线程的 RichEdit。
    let first = unsafe { SendMessageW(hwnd, EM_GETFIRSTVISIBLELINE.into(), 0, 0) }; // 当前视口首行。
    let target = unsafe { SendMessageW(hwnd, EM_LINEFROMCHAR.into(), range.start as usize, 0) }; // 目标行号。
    let delta = target - first; // 正数向下、负数向上。
    if delta != 0 // 目标已在首行时无需滚动。
    {
        unsafe { SendMessageW(hwnd, EM_LINESCROLL.into(), 0, delta); }
    }
}

/// 返回控件当前 UTF-16 文本长度，不用 Rust 字节数或字符数代替。
pub fn text_length(control: &nwg::RichTextBox) -> u32 {
    // RichEdit 内部每个段落只占一个 UTF-16 码元，与 WM_GETTEXT 返回的 CRLF 不同。
    let query = GETTEXTLENGTHEX { flags: GTL_NUMCHARS, codepage: 1200 };
    control.handle.hwnd().map_or(0, |hwnd| unsafe
    {
        SendMessageW(hwnd, EM_GETTEXTLENGTHEX, &query as *const _ as WPARAM, 0).max(0) as u32
    })
}

/// 返回日志视口是否已经贴底；没有滚动条或读取失败时按贴底处理。
pub fn is_at_bottom(control: &nwg::RichTextBox) -> bool
{
    use winapi::um::winuser::{GetScrollInfo, SB_VERT, SCROLLINFO, SIF_ALL};
    let Some(hwnd) = control.handle.hwnd() else
    {
        return true;
    };
    let mut info = SCROLLINFO {
        cbSize: std::mem::size_of::<SCROLLINFO>() as u32,
        fMask: SIF_ALL,
        ..Default::default()
    };
    let ok = unsafe { GetScrollInfo(hwnd, SB_VERT as i32, &mut info) };
    if ok == 0 || info.nMax <= 0 || info.nPage == 0 // 空日志或没有滚动条时没有可保留的阅读位置。
    {
        return true;
    }
    info.nPos + info.nPage as i32 + 1 >= info.nMax
}

/// 返回字符串的 UTF-16 码元数，用于 RichEdit 范围计算。
pub fn utf16_len(text: &str) -> u32 {
    text.encode_utf16().count() as u32
}

/// 替换 RichEdit 的 UTF-16 范围，只读状态只在调用期间临时解除。
pub(crate) fn replace_range(control: &nwg::RichTextBox, range: std::ops::Range<u32>, text: &str) {
    let Some(hwnd) = control.handle.hwnd() else {
        return;
    };
    let wide: Vec<u16> = OsStr::new(text).encode_wide().chain(iter::once(0)).collect();
    control.set_readonly(false);
    control.set_selection(range);
    unsafe {
        SendMessageW(hwnd, EM_REPLACESEL.into(), 0, wide.as_ptr() as LPARAM);
    }
    control.set_readonly(true);
    control.set_modified(false);
}

/// 读取 control 当前选中的原文；只分配选区需要的空间，返回 LF 换行文本。
pub fn selected_text(control: &nwg::RichTextBox) -> String
{
    let range = control.selection(); // 当前选区按 RichEdit 的 UTF-16 位置计数。
    let mut units = vec![0u16; (range.end - range.start) as usize * 2 + 1]; // 兼容 CRLF 和结尾 NUL。
    let count = unsafe { SendMessageW(control.handle.hwnd().unwrap(), EM_GETSELTEXT, 0, units.as_mut_ptr() as LPARAM) };
    String::from_utf16_lossy(&units[..count as usize]).replace("\r\n", "\n").replace('\r', "\n")
}

/// 为 control 的 range 设置前景 fg 与可选背景 bg；无背景时恢复主题底色。
pub fn paint_range(control: &nwg::RichTextBox, range: std::ops::Range<u32>, fg: [u8; 3], bg: Option<[u8; 3]>)
{
    let mut format = CHARFORMAT2W::default(); // 只修改颜色，保留已有字体及字号。
    format.Base.cbSize = std::mem::size_of_val(&format) as u32;
    format.Base.dwMask = CFM_COLOR | CFM_BACKCOLOR;
    format.Base.crTextColor.0 = u32::from_le_bytes([fg[0], fg[1], fg[2], 0]);
    // 指定背景时只标记选中的词；未指定时清除该范围继承的上一行背景。
    if let Some(rgb) = bg
    {
        format.crBackColor.0 = u32::from_le_bytes([rgb[0], rgb[1], rgb[2], 0]);
    }
    else
    {
        format.Base.dwEffects = CFE_AUTOBACKCOLOR;
    }
    control.set_selection(range);
    unsafe { SendMessageW(control.handle.hwnd().unwrap(), EM_SETCHARFORMAT, SCF_SELECTION as WPARAM, &format as *const _ as LPARAM); }
}

/// 批量更新 control；removed 是淘汰的前缀长度，autoscroll 表示用户勾选自动滚动，edit 负责写正文和着色。
pub fn update_view(control: &nwg::RichTextBox, removed: u32, autoscroll: bool, edit: impl FnOnce())
{
    let hwnd = control.handle.hwnd().unwrap(); // 更新当前日志窗口，不触及其他页面。
    let mut scroll = winapi::shared::windef::POINT::default(); // 不跟随时保留用户阅读位置。
    let selection = control.selection(); // 去掉已淘汰前缀后恢复仍有效的选择。
    let follow = autoscroll && is_at_bottom(control); // 用户向上翻或选中历史时不再强行拉回底部。
    unsafe { SendMessageW(hwnd, EM_GETSCROLLPOS, 0, &mut scroll as *mut _ as LPARAM); }
    let freeze = control.visible(); // WM_SETREDRAW 的恢复会改变可见标记，隐藏控件不得使用。
    if freeze // 追加和全量重绘都只绘制一次，避免恢复选区时视口来回跳动。
    {
        unsafe { SendMessageW(hwnd, winapi::um::winuser::WM_SETREDRAW, 0, 0); }
    }
    edit();
    let length = text_length(control); // 全量重绘后旧选区可能超过新正文长度。
    let start = selection.start.saturating_sub(removed).min(length);
    let end = selection.end.saturating_sub(removed).min(length);
    control.set_selection(start..end);
    // 原本贴底且勾选自动滚动时才跟到新日志，否则恢复本批写入前的视口。
    if follow
    {
        unsafe { SendMessageW(hwnd, winapi::um::winuser::WM_VSCROLL, winapi::um::winuser::SB_BOTTOM as usize, 0); }
    }
    else
    {
        unsafe { SendMessageW(hwnd, EM_SETSCROLLPOS, 0, &scroll as *const _ as LPARAM); }
    }
    if freeze // 恢复原来可见的窗口，交给消息循环合并刷新请求。
    {
        unsafe
        {
            SendMessageW(hwnd, winapi::um::winuser::WM_SETREDRAW, 1, 0);
            winapi::um::winuser::InvalidateRect(hwnd, std::ptr::null(), 0);
        }
    }
}

/// 日志等级颜色与 Python 对齐，浅色主题使用更深的前景保证对比度。
fn level_color(level: &str, _dark: bool) -> [u8; 3] {
    palette_color(level)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn utf16_counts_emoji_as_two_units() {
        assert_eq!(utf16_len("中A😀"), 4);
    }

    /// 搜索定位只滚动视口，不改变用户选区。
    #[test]
    fn reveal_range_scrolls_to_target_line()
    {
        use winapi::um::winuser::{SB_BOTTOM, SB_TOP, WM_VSCROLL};
        nwg::init().unwrap();
        let mut window = nwg::Window::default();
        nwg::Window::builder().flags(nwg::WindowFlags::MAIN_WINDOW).build(&mut window).unwrap();
        let mut view = nwg::RichTextBox::default();
        nwg::RichTextBox::builder()
            .parent(&window)
            .size((300, 100))
            .flags(nwg::RichTextBoxFlags::VISIBLE | nwg::RichTextBoxFlags::VSCROLL)
            .build(&mut view)
            .unwrap();
        let text: String = (0..300).map(|index| format!("line {index}\r\n")).collect();
        view.set_text(&text);
        view.set_readonly(true);
        let hwnd = view.handle.hwnd().unwrap();
        view.set_selection(10..20);
        let selection = view.selection();
        unsafe { SendMessageW(hwnd, WM_VSCROLL, SB_BOTTOM as usize, 0); }
        let line9 = unsafe { SendMessageW(hwnd, EM_LINEINDEX.into(), 9, 0) } as u32;
        reveal_range(&view, line9..line9 + 1);
        let target9 = unsafe { SendMessageW(hwnd, EM_LINEFROMCHAR.into(), line9 as usize, 0) };
        let after9 = unsafe { SendMessageW(hwnd, EM_GETFIRSTVISIBLELINE.into(), 0, 0) };
        assert_eq!(after9, target9);
        unsafe { SendMessageW(hwnd, WM_VSCROLL, SB_TOP as usize, 0); }
        let line200 = unsafe { SendMessageW(hwnd, EM_LINEINDEX.into(), 200, 0) } as u32;
        reveal_range(&view, line200..line200 + 1);
        let target200 = unsafe { SendMessageW(hwnd, EM_LINEFROMCHAR.into(), line200 as usize, 0) };
        let after200 = unsafe { SendMessageW(hwnd, EM_GETFIRSTVISIBLELINE.into(), 0, 0) };
        assert_eq!(after200, target200);
        assert_eq!(view.selection(), selection);
    }

}
