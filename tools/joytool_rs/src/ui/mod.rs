pub mod audio_page;
pub mod cloud_page;
pub mod factory_page;
pub mod kit;
pub mod monitor_page;
pub mod splitter;
pub mod text;
pub mod upgrade_page;
pub mod xmodem_page;

pub use audio_page::AudioPage;
pub use cloud_page::CloudPage;
pub use factory_page::FactoryPage;
pub use monitor_page::MonitorPage;
pub use upgrade_page::UpgradePage;
pub use xmodem_page::XmodemPage;

/// 配置 viewport 内的 content 和 bar；height 是完整内容逻辑高度，无返回值。
/// 滚动范围使用真实页面大小，点轨道可整页翻动。
pub fn size_scroll_area(viewport: &nwg::Frame, content: &nwg::Frame, bar: &nwg::ScrollBar, height: u32)
{
    use winapi::um::winuser::{SCROLLINFO, SB_CTL, SIF_PAGE, SIF_RANGE, SetScrollInfo};
    let (width, page) = viewport.size(); // 可见区域逻辑尺寸。
    let overflow = height > page; // 只有内容放不下时才给滚动条留宽。
    let gutter = if overflow { 16 } else { 0 }; // 滚动条单独占右侧，不能遮住输入框。
    let info = SCROLLINFO
    {
        cbSize: std::mem::size_of::<SCROLLINFO>() as u32,
        fMask: SIF_PAGE | SIF_RANGE,
        nMin: 0,
        nMax: height.max(page).saturating_sub(1) as i32,
        nPage: page,
        ..Default::default()
    };
    unsafe { SetScrollInfo(bar.handle.hwnd().unwrap(), SB_CTL as i32, &info, 1); }
    bar.set_visible(overflow);
    bar.set_position(width.saturating_sub(gutter) as i32, 0);
    bar.set_size(gutter, page);
    content.set_size(width.saturating_sub(gutter), height.max(page));
    content.set_position(0, -(bar.pos() as i32));
}

/// 将 viewport 的滚动条及滚轮映射到 content；bar 为该区域的原生滚动条，返回关窗时解绑的句柄。
pub fn bind_scroll_area(viewport: &nwg::Frame, content: &nwg::Frame, bar: &nwg::ScrollBar) -> nwg::RawEventHandler
{
    use winapi::um::winuser::*;
    let slider = bar.handle.hwnd().unwrap(); // 只接管此滚动条，滑块和编辑框自行处理消息。
    let body = content.handle.hwnd().unwrap(); // 只平移现有内容，不重建卡片。
    nwg::bind_raw_event_handler(&viewport.handle, 0x10071, move |_, message, w, l|
    {
        if message != WM_MOUSEWHEEL && (message != WM_VSCROLL || l != slider as isize) // 其他消息继续交给 NWG。
        {
            return None;
        }
        let mut info = SCROLLINFO { cbSize: std::mem::size_of::<SCROLLINFO>() as u32, fMask: SIF_ALL, ..Default::default() }; // 当前位置、视口及正在拖动的滑块位置。
        unsafe { GetScrollInfo(slider, SB_CTL as i32, &mut info); }
        let target = if message == WM_MOUSEWHEEL // 滚轮方向和高分辨率滚轮增量均保留。
        {
            info.nPos - GET_WHEEL_DELTA_WPARAM(w) as i32 * 48 / WHEEL_DELTA as i32
        }
        else
        {
            match (w & 0xffff) as isize
            {
                SB_TOP => 0,
                SB_BOTTOM => info.nMax,
                SB_LINEUP => info.nPos - 24,
                SB_LINEDOWN => info.nPos + 24,
                SB_PAGEUP => info.nPos - info.nPage as i32,
                SB_PAGEDOWN => info.nPos + info.nPage as i32,
                SB_THUMBTRACK | SB_THUMBPOSITION => info.nTrackPos,
                _ => info.nPos,
            }
        };
        info.fMask = SIF_POS;
        info.nPos = target;
        unsafe
        {
            let actual = SetScrollInfo(slider, SB_CTL as i32, &info, 1); // 系统按可滚动范围钳制后的值。
            SetWindowPos(body, std::ptr::null_mut(), 0, -actual, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        Some(0)
    }).expect("绑定页面滚动条失败")
}
