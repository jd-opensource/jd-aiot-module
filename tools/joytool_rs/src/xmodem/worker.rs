/* ========================== XModem worker 框架卡 ==========================
 * 职责：独占第二路串口和部分固件文件，执行纯会话给出的动作。
 *
 *   来源（入口 4）                 关键链路（本模块）                     去向（出口 4）
 * ① 串口 RX ──► ReceiveContext::read_once ─► Session::feed ─► 文件/串口 TX
 * ② 故障命令 ──► ReceiveContext::process_commands ─► Session::trigger_fault ─► TX
 * ③ 单调时钟 ──► ReceiveContext::run ─► Session::tick ─► 周期请求/超时事件
 * ④ 主线程查询 ─► WorkerHandle::snapshot ─► Running/Done/Closed + 按钮
 *
 * [前置条件] read 超时 200ms；完成后释放文件但保持串口直到 close
 * 时序：取消检查 → 故障命令 → tick → read/feed → 执行动作 → 更新状态快照
 * ==================================================================== */

use std::fs::File;
use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc::{Receiver, Sender};
use std::sync::{Arc, Mutex};
use std::thread::{self, JoinHandle};
use std::time::Instant;

use crossbeam_channel::Sender as UiSender;
use serialport::SerialPort;

use crate::events::UiEvent;
use crate::xmodem::fault::{XmodemButtonState, XmodemFault};
use crate::xmodem::report::{Generation, Reporter};
use crate::xmodem::session::{XmodemAction, XmodemSession};

const SERIAL_READ_BUFFER: usize = 4096;
const CLOSED_POLL_MS: u64 = 20;

/// 第二路串口 worker 的当前阶段；Done 包括接收成功和接收失败。
#[derive(Debug, Default, Clone, Copy, PartialEq, Eq)]
pub enum WorkerStatus
{
    #[default]
    Idle, /* 尚未成功打开串口 */
    Running, /* 正在接收且串口打开 */
    Done, /* 接收已结束但串口仍打开 */
    Closed, /* 串口已经关闭 */
}

/// 主线程读取的一次性状态快照；三个查询语义都只由 status 推导。
#[derive(Debug, Default, Clone, Copy, PartialEq, Eq)]
pub struct XmodemSnapshot
{
    pub status: WorkerStatus, /* 当前 worker 阶段 */
    pub buttons: XmodemButtonState, /* 停止键与六故障状态 */
}

impl XmodemSnapshot
{
    /// 返回是否仍在接收；Done 和 Closed 都为 false。
    pub fn running(&self) -> bool
    {
        self.status == WorkerStatus::Running
    }

    /// 返回是否已完成或失败且尚未关闭串口。
    pub fn completed(&self) -> bool
    {
        self.status == WorkerStatus::Done
    }

    /// 返回串口是否仍打开；Running 和 Done 都为 true。
    pub fn open(&self) -> bool
    {
        matches!(self.status, WorkerStatus::Running | WorkerStatus::Done)
    }

    /// 建立关闭后的快照；停止键和六故障全部禁用。
    pub(crate) fn closed() -> Self
    {
        Self {
            status: WorkerStatus::Closed,
            buttons: XmodemButtonState::default(),
        }
    }
}

/// 把真实会话转换为 worker 发布的快照，供接收线程和回归测试共用。
pub(crate) fn session_snapshot(session: &XmodemSession) -> XmodemSnapshot
{
    // 会话结束只代表接收完成或失败，不代表第二路串口已关闭。
    let status = if session.is_finished()
    {
        WorkerStatus::Done
    }
    else
    {
        WorkerStatus::Running
    };
    XmodemSnapshot {
        status,
        buttons: session.buttons(),
    }
}

/// 控制器保存的 worker 句柄；关闭时先取消再等待线程释放文件。
pub(crate) struct WorkerHandle
{
    cancel: Arc<AtomicBool>, /* 请求接收线程退出 */
    commands: Sender<XmodemFault>, /* 故障按钮命令通道 */
    snapshot: Arc<Mutex<XmodemSnapshot>>, /* 接收线程写 Running/Done，主线程写 Closed */
    join: Option<JoinHandle<()>>, /* 等待串口线程结束用 */
}

struct ReceiveContext
{
    port: Box<dyn SerialPort>, /* 第二路独立串口 */
    file: File, /* 成功或失败都保留的二进制文件 */
    output_path: PathBuf, /* 完成日志显示的文件路径 */
    reporter: Reporter, /* 带代际检查的 UI 上报口 */
    session: XmodemSession, /* 纯协议与故障状态 */
    snapshot: Arc<Mutex<XmodemSnapshot>>, /* 主线程查询的状态快照 */
    started: Instant, /* 计算会话毫秒用的单调时钟 */
}

fn send_serial(port: &mut dyn SerialPort, data: &[u8], reporter: &Reporter)
{
    if let Err(error) = port.write_all(data)
    {
        reporter.log(format!("发送失败: {error}"), "err");
    }
}

fn report_finished(reporter: &Reporter, path: &Path, ok: bool, message: String)
{
    let level = if ok
    {
        "ok"
    }
    else
    {
        "err"
    };
    let progress = if ok
    {
        Some(100)
    }
    else
    {
        None
    };
    reporter.log(message.clone(), level);
    reporter.task(message, progress, Some(true));
    reporter.log(format!("文件已保留: {}", path.display()), "mon");
    if ok
    {
        reporter.log(format!("外部校验: certutil -hashfile {} SHA256", path.display()), "mon");
    }
}

fn execute_action(
    action: XmodemAction,
    port: &mut dyn SerialPort,
    file: &mut File,
    reporter: &Reporter,
    path: &Path,
) -> Result<(), String>
{
    match action
    {
        XmodemAction::Send(data) => send_serial(port, &data, reporter),
        XmodemAction::Write(data) =>
        {
            file.write_all(&data).map_err(|error| format!("文件写入失败: {error}"))?;
        }
        XmodemAction::Log { message, level } => reporter.log(message, level),
        XmodemAction::Progress { message, progress } =>
        {
            reporter.task(message, progress, Some(false));
        }
        XmodemAction::Finished { ok, message } => report_finished(reporter, path, ok, message),
    }
    Ok(())
}

fn execute_actions(
    actions: Vec<XmodemAction>,
    port: &mut dyn SerialPort,
    file: &mut File,
    reporter: &Reporter,
    path: &Path,
) -> Result<(), String>
{
    for action in actions
    {
        execute_action(action, port, file, reporter, path)?;
    }
    Ok(())
}

impl WorkerHandle
{
    /// 查询最近一次 worker 发布的状态；锁中毒时仍返回现有快照。
    pub(crate) fn snapshot(&self) -> XmodemSnapshot
    {
        *self.snapshot.lock().unwrap_or_else(|error| error.into_inner())
    }

    /// 查询停止键与六个故障按钮；Done 时全部禁用。
    pub(crate) fn button_state(&self) -> XmodemButtonState
    {
        self.snapshot().buttons
    }

    /// 发送一个故障按钮命令；按钮未启用或 worker 已退出时返回 false。
    pub(crate) fn trigger_fault(&self, fault: XmodemFault) -> bool
    {
        if !self.button_state().faults_enabled
        {
            return false;
        }
        self.commands.send(fault).is_ok()
    }

    /// 请求线程退出并等待文件和串口关闭；调用方已先使本代际失效。
    pub(crate) fn stop(&mut self)
    {
        self.cancel.store(true, Ordering::SeqCst);
        if let Some(join) = self.join.take()
        {
            let _ = join.join();
        }
        // join 后接收线程已经退出，串口也已释放，主线程再发布 Closed。
        *self.snapshot.lock().unwrap_or_else(|error| error.into_inner()) = XmodemSnapshot::closed();
    }
}

impl ReceiveContext
{
    fn now_ms(&self) -> u64
    {
        self.started.elapsed().as_millis() as u64
    }

    /// 把当前会话阶段和按钮一次性发布给主线程。
    fn sync_snapshot(&self)
    {
        let mut snapshot = self.snapshot.lock().unwrap_or_else(|error| error.into_inner());
        *snapshot = session_snapshot(&self.session);
    }

    fn run_actions(&mut self, actions: Vec<XmodemAction>)
    {
        let result = execute_actions(
            actions,
            &mut *self.port,
            &mut self.file,
            &self.reporter,
            &self.output_path,
        );
        if let Err(reason) = result
        {
            let failed = self.session.fail(reason);
            let _ = execute_actions(
                failed,
                &mut *self.port,
                &mut self.file,
                &self.reporter,
                &self.output_path,
            );
        }
    }

    fn process_commands(&mut self, commands: &Receiver<XmodemFault>)
    {
        while let Ok(fault) = commands.try_recv()
        {
            let actions = self.session.trigger_fault(fault, self.now_ms());
            self.run_actions(actions);
            if self.session.is_finished()
            {
                return;
            }
        }
    }

    fn read_once(&mut self)
    {
        let mut buffer = [0_u8; SERIAL_READ_BUFFER];
        match self.port.read(&mut buffer)
        {
            Ok(count) if count > 0 =>
            {
                let actions = self.session.feed(&buffer[..count], self.now_ms());
                self.run_actions(actions);
            }
            Ok(_) => {}
            Err(error) if error.kind() == std::io::ErrorKind::TimedOut => {}
            Err(error) =>
            {
                let failed = self.session.fail(format!("串口读失败: {error}"));
                self.run_actions(failed);
            }
        }
    }

    fn run(mut self, cancel: Arc<AtomicBool>, commands: Receiver<XmodemFault>) -> Box<dyn SerialPort>
    {
        while !cancel.load(Ordering::SeqCst)
        {
            self.process_commands(&commands);
            let actions = self.session.tick(self.now_ms());
            self.run_actions(actions);
            self.sync_snapshot();
            if self.session.is_finished()
            {
                break;
            }
            self.read_once();
        }
        self.port
    }
}

fn hold_port_until_closed(_port: Box<dyn SerialPort>, cancel: &AtomicBool)
{
    while !cancel.load(Ordering::SeqCst)
    {
        thread::sleep(std::time::Duration::from_millis(CLOSED_POLL_MS));
    }
}

fn worker_main(
    port: Box<dyn SerialPort>,
    file: File,
    output_path: PathBuf,
    reporter: Reporter,
    cancel: Arc<AtomicBool>,
    snapshot: Arc<Mutex<XmodemSnapshot>>,
    commands: Receiver<XmodemFault>,
)
{
    let context = ReceiveContext {
        port,
        file,
        output_path,
        reporter,
        session: XmodemSession::new(0),
        snapshot,
        started: Instant::now(),
    };
    let port = context.run(cancel.clone(), commands);
    hold_port_until_closed(port, &cancel);
}

fn spawn_thread(
    port: Box<dyn SerialPort>,
    file: File,
    output_path: PathBuf,
    reporter: Reporter,
    cancel: Arc<AtomicBool>,
    snapshot: Arc<Mutex<XmodemSnapshot>>,
    commands: Receiver<XmodemFault>,
    generation_id: u64,
) -> std::io::Result<JoinHandle<()>>
{
    thread::Builder::new().name(format!("xmodem-{generation_id}")).spawn(move || {
        worker_main(port, file, output_path, reporter, cancel, snapshot, commands);
    })
}

/// 启动独占串口 worker，并立即上报“等待 OTA”的零进度状态。
pub(crate) fn spawn_worker(
    port: Box<dyn SerialPort>,
    file: File,
    output_path: PathBuf,
    bus: UiSender<UiEvent>,
    generation: Generation,
    generation_id: u64,
) -> std::io::Result<WorkerHandle>
{
    let cancel = Arc::new(AtomicBool::new(false));
    // 打开后立即发布 Running：停止键可用，六故障等待 XMODEM 数据阶段。
    let snapshot = Arc::new(Mutex::new(session_snapshot(&XmodemSession::new(0))));
    let (command_sender, command_receiver) = std::sync::mpsc::channel();
    let reporter = Reporter::new(bus, generation, generation_id);
    let join = spawn_thread(
        port,
        file,
        output_path,
        reporter.clone(),
        cancel.clone(),
        snapshot.clone(),
        command_receiver,
        generation_id,
    )?;
    reporter.log("等待 ESP32 发起 OTA…".to_string(), "ok");
    reporter.task("等待 ESP32 发起 OTA…  (0 包 / 0 字节)".to_string(), Some(0), Some(false));
    Ok(WorkerHandle {
        cancel,
        commands: command_sender,
        snapshot,
        join: Some(join),
    })
}
