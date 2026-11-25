#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

/* ========================== JOYTOOL 入口框架卡 ==========================
 * 职责：装载主程序模块并启动原生 Windows 事件循环。
 *
 * 来源（入口 1）          关键链路（本模块）                    去向（出口 1）
 * ① 进程启动 ─► main ─► nwg::init ─► App::build_ui ─► dispatch_thread_events ─► 窗口
 *
 * 时序：初始化 GUI → 设置中文字体 → 建主窗口 → 消息循环 → 正常退出
 * ==================================================================== */

extern crate native_windows_derive as nwd;
extern crate native_windows_gui as nwg;

mod app;
mod audio;
mod cloud;
mod commands;
mod events;
mod factory;
mod log;
mod ota;
mod paths;
mod player;
mod serial;
mod settings;
mod theme;
mod ticker;
mod ui;
mod win32;
mod xmodem;

use app::App;
use native_windows_gui::NativeUi;

/// Python splitlines 接受的行尾字符；离线日志及 TTS 输入共用，如何保留空行由各自入口决定。
const TEXT_LINE_ENDS: [char; 10] = ['\n', '\r', '\u{b}', '\u{c}', '\u{1c}', '\u{1d}', '\u{1e}', '\u{85}', '\u{2028}', '\u{2029}'];

/// 初始化原生 GUI 并进入主窗口消息循环。
fn main() {
    nwg::init().expect("Failed to init Native Windows GUI");
    // 先按系统 DPI 建好字体并设为全局默认，再建窗口，避免控件先拿到系统小字号。
    let _fonts = ui::kit::init();
    // 默认主题是深色：建控件前打开系统暗色模式，组合框和复选框才会用暗色底。
    win32::enable_app_dark_mode(true);
    let _app = App::build_ui(App::default()).expect("Failed to build JOYTOOL UI");
    nwg::dispatch_thread_events();
}
