/* ========================== Win32 适配框架卡 ==========================
 * 职责：集中处理标题栏、进程内存、资源管理器和 UTF-16 系统调用。
 *
 * 来源（入口 3）          关键链路（本模块）                    去向（出口 3）
 * ① 主题切换 ─► set_dark_title_bar ─► DwmSetWindowAttribute ─► 窗口标题栏
 * ② 状态/压测 ─► process_memory ─► GetProcessMemoryInfo ─► 工作集/私有字节
 * ③ 日志目录 ─► open_in_explorer ─► ShellExecuteW ─► Windows 资源管理器
 * ================================================================== */

use native_windows_gui as nwg;
use std::ffi::OsStr;
use std::io;
use std::iter;
use std::mem;
use std::os::windows::ffi::OsStrExt;
use std::path::Path;
use std::ptr;
use winapi::shared::minwindef::DWORD;
use winapi::um::dwmapi::DwmSetWindowAttribute;
use winapi::um::processthreadsapi::GetCurrentProcess;
use winapi::um::psapi::{GetProcessMemoryInfo, PROCESS_MEMORY_COUNTERS};
use winapi::um::shellapi::ShellExecuteW;
use winapi::um::libloaderapi::{GetProcAddress, GetModuleHandleW};
use winapi::um::commctrl::LVM_GETHEADER;
use winapi::um::uxtheme::SetWindowTheme;
use winapi::um::winuser::{GetWindowTextLengthW, GetWindowTextW, SendMessageW, SW_SHOW};

const DWMWA_USE_IMMERSIVE_DARK_MODE: DWORD = 20;
const SHELL_EXECUTE_OK: usize = 32;

/// 进程内存快照，全部单位为字节。
#[derive(Clone, Copy, Debug, Default)]
pub struct ProcessMemory {
    pub working_set: u64,
    pub private_bytes: u64,
}

/// 按当前配色切换 Windows 标题栏明暗；旧系统不支持时保持系统默认。
pub fn set_dark_title_bar(window: &nwg::Window, dark: bool) {
    let Some(hwnd) = window.handle.hwnd() else {
        return;
    };
    let enabled = i32::from(dark);
    unsafe {
        DwmSetWindowAttribute(
            hwnd,
            DWMWA_USE_IMMERSIVE_DARK_MODE,
            &enabled as *const i32 as *const _,
            mem::size_of::<i32>() as u32,
        );
    }
}

/// 给列表控件和表头应用系统深色/浅色主题；dark 为 true 时使用 DarkMode_Explorer。
pub fn set_list_theme(control: &nwg::ControlHandle, dark: bool)
{
    let Some(hwnd) = control.hwnd() else
    {
        return;
    };
    let name: Vec<u16> = if dark { "DarkMode_Explorer" } else { "Explorer" }
        .encode_utf16().chain(std::iter::once(0)).collect();
    unsafe
    {
        SetWindowTheme(hwnd, name.as_ptr(), std::ptr::null());
        let header = SendMessageW(hwnd, LVM_GETHEADER, 0, 0) as winapi::shared::windef::HWND; // 表头是列表控件的子窗口。
        if !header.is_null()
        {
            SetWindowTheme(header, name.as_ptr(), std::ptr::null());
        }
    }
}

/// 读取当前进程工作集和私有内存，失败时返回系统错误。
pub fn process_memory() -> io::Result<ProcessMemory> {
    let mut counters = PROCESS_MEMORY_COUNTERS::default();
    counters.cb = mem::size_of::<PROCESS_MEMORY_COUNTERS>() as u32;
    let ok = unsafe {
        GetProcessMemoryInfo(
            GetCurrentProcess(),
            &mut counters,
            mem::size_of::<PROCESS_MEMORY_COUNTERS>() as u32,
        )
    };
    if ok == 0 {
        return Err(io::Error::last_os_error());
    }
    Ok(ProcessMemory {
        working_set: counters.WorkingSetSize as u64,
        private_bytes: counters.PagefileUsage as u64,
    })
}

/// 在资源管理器中打开已存在的目录，不经过 cmd.exe，避免路径注入。
pub fn open_in_explorer(path: &Path) -> io::Result<()> {
    let operation = wide("open");
    let target = wide_path(path);
    let result = unsafe {
        ShellExecuteW(
            ptr::null_mut(),
            operation.as_ptr(),
            target.as_ptr(),
            ptr::null(),
            ptr::null(),
            SW_SHOW,
        )
    };
    if result as usize <= SHELL_EXECUTE_OK {
        return Err(io::Error::last_os_error());
    }
    Ok(())
}

/// 读取任意 Win32 控件的当前文本，包含 ComboBox 手工输入但未选中的值。
pub fn control_text(handle: &nwg::ControlHandle) -> String {
    let Some(hwnd) = handle.hwnd() else {
        return String::new();
    };
    let length = unsafe { GetWindowTextLengthW(hwnd) };
    let mut buffer = vec![0u16; length as usize + 1];
    let copied = unsafe { GetWindowTextW(hwnd, buffer.as_mut_ptr(), buffer.len() as i32) };
    buffer.truncate(copied.max(0) as usize);
    String::from_utf16_lossy(&buffer)
}

/// 把 Rust 字符串转成以 NUL 结尾的 UTF-16。
fn wide(text: &str) -> Vec<u16> {
    OsStr::new(text).encode_wide().chain(iter::once(0)).collect()
}

/// 把路径原样转成 UTF-16，不规范化或拼接 shell 参数。
fn wide_path(path: &Path) -> Vec<u16> {
    path.as_os_str().encode_wide().chain(iter::once(0)).collect()
}

/// 把静态 palette 应用于 window 的系统控件和布局容器；不建立私有画刷。
pub fn set_native_theme(window: &nwg::Window, palette: &'static crate::theme::Palette)
{
    let dark = palette.mode.is_dark(); // 系统按钮使用原生明暗样式，面板使用具体主题色。
    enable_app_dark_mode(dark);
    // 卡片、按钮和滑块的底色与圆角统一交给 ui::kit 绘制。
    crate::ui::kit::apply_theme(window, palette);
}

/// 打开或关闭进程级暗色模式；系统不支持时静默跳过。
/// 参数 dark 为 true 表示暗色；无返回值。建控件前调用才能让组合框和复选框用暗色底。
pub fn enable_app_dark_mode(dark: bool)
{
    unsafe
    {
        if let Some((_, preferred, flush)) = dark_mode_functions() // 系统提供暗色接口时才使用。
        {
            preferred(i32::from(dark));
            flush();
        }
    }
}

/// 动态读取 Windows 深色模式接口，避免旧系统加载失败。
pub(crate) unsafe fn dark_mode_functions() -> Option<(
    unsafe extern "system" fn(winapi::shared::windef::HWND, i32) -> i32,
    unsafe extern "system" fn(i32) -> i32,
    unsafe extern "system" fn(),
)> {
    let module = unsafe { GetModuleHandleW(wide("uxtheme.dll").as_ptr()) };
    if module.is_null() {
        return None;
    }
    let allow = unsafe { GetProcAddress(module, 133 as usize as *const i8) };
    let preferred = unsafe { GetProcAddress(module, 135 as usize as *const i8) };
    let flush = unsafe { GetProcAddress(module, 136 as usize as *const i8) };
    if allow.is_null() || preferred.is_null() || flush.is_null() {
        return None;
    }
    Some((
        unsafe { std::mem::transmute(allow) },
        unsafe { std::mem::transmute(preferred) },
        unsafe { std::mem::transmute(flush) },
    ))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn current_process_memory_is_available() {
        let usage = process_memory().unwrap();
        assert!(usage.working_set > 0);
        assert!(usage.private_bytes > 0);
    }
}
