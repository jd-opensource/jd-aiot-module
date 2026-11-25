/* ========================== 串口动作框架卡 ==========================
 * 职责：把连接、发送、循环和编译烧录按钮接到唯一引擎。
 *
 * 来源（入口 6）          关键链路（本模块）                    去向（出口 4）
 * ① 连接/断开 ─► start/stop_serial ─► SerialController ─► COM 与滚动日志
 * ② 自由/命令发送 ─► parse_tx ─► send_display ─► 单写者 worker
 * ③ 循环按钮 ─► toggle_loop_send ─► 克隆发送句柄 + 可停止延时 ─► 顺序发送
 * ④ 编译烧录 ─► run_tool ─[烧录先停监视]─► BuildController ─► PowerShell/idf.py
 * ⑤ 任务完成 ─► on_task_event ─[需要重连]─► start_serial ─► 原 COM 口
 * ⑥ 关窗 ─► shutdown_serial ─► 停循环/串口/子进程 ─► 资源释放
 * ================================================================== */

use super::*;
use crate::events::TaskEvent;
use crate::serial::{BuildRequest, SerialConfig, ToolKind};
use std::path::{Path, PathBuf};
use std::sync::atomic::Ordering;
use std::thread;
use std::time::{Duration, Instant};

impl App {
    /// 返回默认 ESP-IDF 工程根，优先从 exe 和当前目录向上找 CMakeLists.txt。
    pub(super) fn default_project_root(&self) -> String {
        if let Some(path) = std::env::current_exe().ok().and_then(|path| find_project(path.as_path())) {
            return path.to_string_lossy().to_string();
        }
        if let Some(path) = std::env::current_dir().ok().and_then(|path| find_project(&path)) {
            return path.to_string_lossy().to_string();
        }
        std::env::current_dir().unwrap_or_default().to_string_lossy().to_string()
    }

    /// 按当前 active 状态连接或断开。
    pub(super) fn toggle_serial(&self) {
        if self.serial.borrow().query().active {
            self.stop_serial();
        }
        else {
            self.start_serial();
        }
    }

    /// 启动串口监视；空端口直接提示，非法波特率回退 115200。
    pub(super) fn start_serial(&self) {
        let port = win32::control_text(&self.monitor.port.handle).trim().to_string();
        if port.is_empty() {
            self.status.set_text("!! 未选择端口");
            return;
        }
        let baud = win32::control_text(&self.monitor.baud_combo.handle)
            .trim().parse().unwrap_or(115200);
        let config = SerialConfig {
            port,
            baud,
            reset_on_connect: monitor_actions::is_checked(&self.monitor.reset_on_connect_check),
            log_dir: self.paths.logs_dir(),
        };
        let result = self.serial.borrow_mut().start(config);
        match result {
            Ok(()) => {
                let status = self.serial.borrow().query();
                let path = status.log_path.unwrap_or_default().to_string_lossy().to_string();
                self.monitor.log_file_input.set_text(&path);
                self.monitor.connect_button.set_text("断开");
            }
            Err(error) => self.push_monitor_log("MON", format!("!! 启动监视失败: {error}")),
        }
    }

    /// 停止循环与串口监视，释放当前日志文件句柄。
    pub(super) fn stop_serial(&self) {
        self.stop_loop_send();
        self.factory_controller.borrow().cancel();
        self.serial.borrow_mut().stop();
        self.monitor.log_file_input.set_text("未在记录日志 (连接串口后自动生成)");
        self.monitor.connect_button.set_text("连接");
    }

    /// 解析并发送文本或 HEX；文本显示原文，HEX 显示大写字节。
    pub(super) fn send_serial_text(&self, data: String, hex: bool, crlf: bool) {
        if self.factory_controller.borrow().is_running() {
            self.push_monitor_log("MON", "!! 产测进行中, 暂停其它发送".into());
            return;
        }
        if self.ota_controller.borrow().is_running() {
            self.push_monitor_log("MON", "!! US673 串口烧录进行中, 暂停其它发送".into());
            return;
        }
        if self.audio_busy.get() || self.audio_connected.get() {
            self.push_monitor_log("MON", "!! 录音控制进行中，无法手动发送 AT".into());
            return;
        }
        if !self.serial.borrow().query().connected {
            self.push_monitor_log("MON", "!! 未连接, 无法发送".into());
            return;
        }
        let payload = match jproto::send::parse_tx(&data, hex, crlf) {
            Ok(payload) => payload,
            Err(error) => {
                self.push_monitor_log("MON", format!("!! 数据解析失败: {error}  [{data}]"));
                return;
            }
        };
        let display = if hex {
            format!("PC-TX> {}", jproto::fmt::hex_upper(&payload))
        }
        else {
            format!("PC-TX> {data}")
        };
        if let Err(error) = self.serial.borrow().send_display(payload, display) {
            self.push_monitor_log("MON", format!("!! 发送失败: {error}"));
        }
    }

    /// 启动或停止按命令表顺序循环发送。
    pub(super) fn toggle_loop_send(&self) {
        if self.monitor_runtime.borrow().loop_running.load(Ordering::Relaxed) {
            self.stop_loop_send();
            return;
        }
        if self.factory_controller.borrow().is_running() {
            self.push_monitor_log("MON", "!! 产测进行中, 无法启动循环发送".into());
            return;
        }
        if self.ota_controller.borrow().is_running() {
            self.push_monitor_log("MON", "!! US673 升级中, 无法启动循环发送".into());
            return;
        }
        if self.audio_busy.get() || self.audio_connected.get() {
            self.push_monitor_log("MON", "!! 录音控制进行中，无法启动循环发送".into());
            return;
        }
        if !self.serial.borrow().query().connected {
            self.push_monitor_log("MON", "!! 未连接, 无法循环发送".into());
            return;
        }
        self.apply_command_edit();
        let commands = self.commands.clone();
        let running = self.monitor_runtime.borrow().loop_running.clone();
        running.store(true, Ordering::Relaxed);
        let sender = self.serial.borrow().send_handle();
        let ui = self.events.sender();
        let join = thread::spawn(move || loop_worker(commands, sender, running, ui));
        self.monitor_runtime.borrow_mut().loop_thread = Some(join);
        self.sync_loop_controls(true);
    }

    /// 停止循环并等待最多一个 20ms 延时切片结束。
    pub(super) fn stop_loop_send(&self) {
        let running = self.monitor_runtime.borrow().loop_running.clone();
        running.store(false, Ordering::Relaxed);
        if let Some(join) = self.monitor_runtime.borrow_mut().loop_thread.take() {
            let _ = join.join();
        }
        self.sync_loop_controls(false);
    }

    /// 同步两处循环按钮与发送面板可用状态。
    fn sync_loop_controls(&self, running: bool) {
        self.monitor.loop_send_button.set_text(if running { "停止循环" } else { "循环发送" });
        self.loop_global_btn.set_visible(running);
    }

    /// 按 kind 启动编译、烧录或编译+烧录；预检通过后才释放正在监视的串口。
    pub(super) fn run_tool(&self, kind: &str)
    {
        if self.build.borrow().is_running() // 同时只允许一个 IDF 子进程。
        {
            self.push_monitor_log("MON", "!! 已有编译/烧录任务在运行, 请稍候".into());
            return;
        }
        if self.factory_controller.borrow().is_running() // 产测持有串口，不中断其工作流。
        {
            self.push_monitor_log("MON", "!! 产测进行中, 请稍候".into());
            return;
        }
        if self.ota_controller.borrow().is_running() // US673 透传升级持有同一串口。
        {
            self.push_monitor_log("MON", "!! US673 串口烧录进行中, 请稍候".into());
            return;
        }
        let kind = match kind // 监视页三个按钮对应的工具操作。
        {
            "build" => ToolKind::Build,
            "flash" => ToolKind::Flash,
            _ => ToolKind::BuildFlash,
        };
        let folder = self.monitor.project_dir_input.text(); // 允许留空，处理与 Python 相同的主目录前缀。
        let root = match folder.trim() // 只展开独立的 ~ 路径组件，不改目录名中的普通字符。
        {
            "" => PathBuf::from(self.default_project_root()),
            path => Path::new(path).strip_prefix("~").ok().and_then(|rest| std::env::home_dir().map(|home| home.join(rest)))
                .unwrap_or_else(|| PathBuf::from(path)),
        };
        let selected = win32::control_text(&self.monitor.port.handle); // 纯编译不需要枚举或打开端口。
        let port = if kind.needs_port() && selected.trim().is_empty() // 仅烧录且未选择时尝试自动识别。
        {
            crate::serial::detect_esp32_port().unwrap_or_default()
        }
        else
        {
            selected
        };
        let request = match BuildRequest::new(kind, root, &port) // 预检在释放串口之前完成。
        {
            Ok(request) => request,
            Err(error) =>
            {
                self.push_monitor_log("MON", format!("!! {error}"));
                return;
            }
        };
        let release = kind.needs_port() && self.serial.borrow().query().active; // 仅将活跃监视交给烧录任务。
        if release
        {
            self.push_monitor_log("MON", "=== 烧录前断开串口, 释放端口给 esptool ===".into());
            self.stop_serial();
            self.monitor_runtime.borrow_mut().tool_reconnect = true;
        }
        let started = self.build.borrow_mut().start(request); // 释放控制器借用后再操作窗口或回滚监视。
        match started
        {
            Ok(()) =>
            {
                self.set_tool_buttons(false);
                self.monitor.connect_button.set_enabled(!kind.needs_port()); // 烧录期间禁止抢占端口，纯编译不影响连接。
            }
            Err(error) =>
            {
                self.push_monitor_log("MON", format!("!! {error}"));
                self.finish_tool_task();
            }
        }
    }

    /// 设置三个工具按钮与连接按钮的可用状态。
    pub(super) fn set_tool_buttons(&self, enabled: bool) {
        self.monitor.build_button.set_enabled(enabled);
        self.monitor.flash_button.set_enabled(enabled);
        self.monitor.build_flash_button.set_enabled(enabled);
        self.monitor.connect_button.set_enabled(enabled);
    }

    /// 处理编译烧录与循环任务事件。
    pub(super) fn on_task_event(&self, event: UiEvent) {
        let UiEvent::Task(task) = event else {
            return;
        };
        match task.kind.as_str()
        {
            "loop" | "build" | "flash" | "buildflash" => self.push_monitor_log("MON", task.message.clone()),
            "us673" if task.finished.is_some() || task.progress.is_none() => self.push_monitor_log("MON", task.message.clone()),
            _ => {} // 产测、音频、XModem 的页面日志和进度不混入串口会话。
        }
        match task.kind.as_str() {
            "loop" => self.sync_loop_controls(false),
            "build" | "flash" | "buildflash" =>
            {
                if task.finished.is_some() // 开始消息只写入串口监视；接收终态后才恢复工具和连接。
                {
                    self.build.borrow_mut().shutdown();
                    self.set_tool_buttons(true);
                    self.finish_tool_task();
                }
            }
            _ => self.forward_task_event(task),
        }
    }

    /// 编译烧录结束后按需恢复原串口。
    fn finish_tool_task(&self) {
        let reconnect = self.monitor_runtime.borrow().tool_reconnect;
        self.monitor_runtime.borrow_mut().tool_reconnect = false;
        if reconnect // 仅恢复此次为了烧录而主动释放的监视。
        {
            self.push_monitor_log("MON", "=== 烧录结束, 重新连接串口 ===".into());
            self.start_serial();
        }
    }

    /// 关窗前停止循环、串口和编译烧录子进程。
    pub(super) fn shutdown_serial(&self) {
        self.stop_loop_send();
        self.serial.borrow_mut().shutdown();
        self.build.borrow_mut().shutdown();
    }
}

/// 从起始路径及其祖先查找含 CMakeLists.txt 与 main 的工程根。
fn find_project(start: &Path) -> Option<PathBuf> {
    let directory = if start.is_dir() { start } else { start.parent()? };
    for ancestor in directory.ancestors() {
        if ancestor.join("CMakeLists.txt").is_file() && ancestor.join("main").is_dir() {
            return Some(ancestor.to_path_buf());
        }
    }
    None
}

/// 循环发送 worker；每 20ms 检查一次停止标志，空循环立即退出。
fn loop_worker(
    commands: std::sync::Arc<std::sync::RwLock<crate::commands::CommandBook>>,
    serial: crate::serial::SerialSendHandle,
    running: std::sync::Arc<std::sync::atomic::AtomicBool>,
    ui: crossbeam_channel::Sender<UiEvent>,
) {
    let mut had_any = false;
    while running.load(Ordering::Relaxed) {
        let rows = commands.read().unwrap_or_else(|error| error.into_inner()).rows().to_vec();
        let mut sent_any = false;
        for row in rows.iter().filter(|row| row.loop_enabled && !row.data.trim().is_empty()) {
            if !running.load(Ordering::Relaxed) {
                break;
            }
            sent_any = true;
            had_any = true;
            send_loop_row(&serial, row);
            wait_loop_delay(row.delay_ms, &running);
        }
        if !sent_any {
            break;
        }
    }
    running.store(false, Ordering::Relaxed);
    let message = if had_any {
        "=== 循环发送已停止 ==="
    }
    else {
        "!! 无勾选'循环'的命令, 已停止"
    };
    crate::events::emit(&ui, UiEvent::Task(TaskEvent {
        kind: "loop".into(),
        message: message.into(),
        progress: None,
        finished: None,
    }));
}

/// 发送一条循环命令；错误通过 SerialEvent 回到监视区。
fn send_loop_row(serial: &crate::serial::SerialSendHandle, row: &crate::commands::CommandRow) {
    let Ok(payload) = jproto::send::parse_tx(&row.data, row.hex, false) else {
        return;
    };
    let display = if row.hex {
        format!("PC-TX> {}", jproto::fmt::hex_upper(&payload))
    }
    else {
        format!("PC-TX> {}", row.data)
    };
    let _ = serial.send_display(payload, display);
}

/// 等待一条命令的延时，每 20ms 切片让停止立即生效；负数按 Python 的 max(0, delay) 当作 0。
fn wait_loop_delay(delay_ms: i64, running: &std::sync::Arc<std::sync::atomic::AtomicBool>) {
    let end = Instant::now() + Duration::from_millis(delay_ms.max(0) as u64);
    while running.load(Ordering::Relaxed) && Instant::now() < end {
        thread::sleep(Duration::from_millis(20));
    }
}
