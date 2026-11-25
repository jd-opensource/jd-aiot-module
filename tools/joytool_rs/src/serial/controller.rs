/* ========================== 串口控制框架卡 ==========================
 * 职责：公开 native 控制 API，管理唯一 worker，并提供 AT/CIAS 订阅入口。
 *
 * 来源（入口 6）          关键链路（本模块）                    去向（出口 3）
 * ① start ─► RotatingLog::create ─► worker::spawn ─► 单 worker/串口
 * ② send_handle ─► SerialSendHandle ─► 当前 Command Sender ─► 各业务 worker
 * ③ send/set_passthrough ─► 有界 Command 队列 ─► worker 串行执行
 * ④ query ─► Arc<Mutex<SerialStatus>> ─► 一致快照
 * ⑤ subscribe_* ─► Subscribers::subscribe ─► 独立 Receiver
 * ⑥ stop/shutdown ─► Command::Stop ─► join/清当前 Sender ─► 旧 handle 失效
 *
 * [前置条件] worker 存在期间只有它写连接快照；控制线程只在启动前/join 后改写
 * 时序：启动成功 → send 仅表示入队 → worker write_all → SendComplete 表示实际结果
 * ================================================================== */

use crate::events::UiEvent;
use crate::serial::events::{FrameSubscription, Subscribers};
use crate::serial::log::RotatingLog;
use crate::serial::ports::DEFAULT_BAUD;
use crate::serial::worker::{self, Command, WorkerArgs, WorkerHandle};
use crossbeam_channel::Sender;
use jproto::at::AtFrame;
use jproto::cias::CiasFrame;
use std::collections::BTreeMap;
use std::error::Error;
use std::fmt::{Display, Formatter};
use std::path::PathBuf;
use std::sync::atomic::AtomicU64;
use std::sync::{Arc, Mutex, MutexGuard, RwLock};

pub const COMMAND_CAPACITY: usize = 256;
pub const MAX_SEND_BYTES: usize = 64 * 1024;
type CommandSlot = Arc<Mutex<Option<Sender<Command>>>>;

/// 启动参数；reset_on_connect 默认 false，连接与断开都不主动复位。
#[derive(Debug, Clone)]
pub struct SerialConfig
{
    pub port: String,
    pub baud: u32,
    pub reset_on_connect: bool,
    pub log_dir: PathBuf,
}

/// 查询快照；active=true 且 connected=false 表示正在等待每秒重连。
#[derive(Debug, Clone)]
pub struct SerialStatus
{
    pub active: bool,
    pub connected: bool,
    pub port: String,
    pub baud: u32,
    pub log_path: Option<PathBuf>,
    pub passthrough: bool,
}

/// 调用立即发现的错误；发送过程中的硬件错误由 SendComplete 上报。
#[derive(Debug)]
pub enum SerialError
{
    EmptyPort,
    InvalidBaud,
    NotStarted,
    PayloadTooLarge
    {
        actual: usize,
        maximum: usize,
    },
    QueueFull,
    QueueClosed,
    Log(String),
    Thread(String),
}

/// 可克隆发送入口；只共享当前命令端和状态，不持有 SerialPort。
#[derive(Clone)]
pub struct SerialSendHandle
{
    commands: CommandSlot,
    status: Arc<Mutex<SerialStatus>>,
}

/// 唯一串口 worker 的拥有者；不可克隆，防止两个控制者同时 stop/start。
pub struct SerialController
{
    ui: Sender<UiEvent>,
    dropped_logs: Arc<AtomicU64>,
    response_specs: Arc<RwLock<BTreeMap<u16, crate::commands::ResponseSpec>>>,
    status: Arc<Mutex<SerialStatus>>,
    commands: CommandSlot,
    at_subscribers: Arc<Mutex<Subscribers<AtFrame>>>,
    cias_subscribers: Arc<Mutex<Subscribers<CiasFrame>>>,
    worker: Option<WorkerHandle>,
}

impl Default for SerialConfig
{
    /// 建立常用默认配置；返回空端口、115200 波特率、不复位和 logs 目录。
    fn default() -> Self
    {
        Self {
            port: String::new(),
            baud: DEFAULT_BAUD,
            reset_on_connect: false,
            log_dir: PathBuf::from("logs"),
        }
    }
}

impl Default for SerialStatus
{
    /// 建立未启动快照，无端口和日志文件。
    fn default() -> Self
    {
        Self {
            active: false,
            connected: false,
            port: String::new(),
            baud: DEFAULT_BAUD,
            log_path: None,
            passthrough: false,
        }
    }
}

impl Display for SerialError
{
    /// 格式化调用错误；output 为目标，返回格式结果。
    fn fmt(&self, output: &mut Formatter<'_>) -> std::fmt::Result
    {
        match self
        {
            Self::EmptyPort => write!(output, "未选择串口"),
            Self::InvalidBaud => write!(output, "波特率必须大于 0"),
            Self::NotStarted => write!(output, "串口监视尚未启动"),
            Self::PayloadTooLarge {
                actual,
                maximum,
            } =>
            {
                write!(output, "发送数据 {actual} 字节，超过单条上限 {maximum} 字节")
            }
            Self::QueueFull => write!(output, "串口发送队列已满，本次未入队"),
            Self::QueueClosed => write!(output, "串口 worker 已退出"),
            Self::Log(message) => write!(output, "创建串口日志失败: {message}"),
            Self::Thread(message) => write!(output, "创建串口 worker 失败: {message}"),
        }
    }
}

impl Error for SerialError {}

/// 读取快照锁；mutex 为状态锁，中毒后仍返回最后一致数据。
fn lock_status(mutex: &Mutex<SerialStatus>) -> MutexGuard<'_, SerialStatus>
{
    mutex.lock().unwrap_or_else(|error| error.into_inner())
}

/// 克隆当前命令端；commands 为共享槽，worker 停止后返回 NotStarted。
fn current_sender(commands: &CommandSlot) -> Result<Sender<Command>, SerialError>
{
    let sender = commands.lock().unwrap_or_else(|error| error.into_inner()).clone();
    sender.ok_or(SerialError::NotStarted)
}

impl SerialSendHandle
{
    /// 检查是否已启动；未启动返回 NotStarted，已启动返回 Ok。
    fn ensure_active(&self) -> Result<(), SerialError>
    {
        if !lock_status(&self.status).active
        {
            return Err(SerialError::NotStarted);
        }
        Ok(())
    }

    /// 发送原始字节；data 为有上限的一条请求，默认按 HEX 记录 PC-TX。
    pub fn send(&self, data: Vec<u8>) -> Result<(), SerialError>
    {
        self.enqueue_send(data, None)
    }

    /// 发送并指定显示；display 应含完整 PC-TX> 前缀，文本模式可传原文。
    pub fn send_display(&self, data: Vec<u8>, display: String) -> Result<(), SerialError>
    {
        self.enqueue_send(data, Some(display))
    }

    /// 把发送请求放进当前 worker；data/display 为字节与可选显示，返回入队结果。
    fn enqueue_send(&self, data: Vec<u8>, display: Option<String>) -> Result<(), SerialError>
    {
        self.ensure_active()?;
        if data.len() > MAX_SEND_BYTES
        {
            return Err(SerialError::PayloadTooLarge {
                actual: data.len(),
                maximum: MAX_SEND_BYTES,
            });
        }
        let sender = current_sender(&self.commands)?;
        sender
            .try_send(Command::Send {
                data,
                display,
            })
            .map_err(|error| match error
            {
                crossbeam_channel::TrySendError::Full(_) => SerialError::QueueFull,
                crossbeam_channel::TrySendError::Disconnected(_) => SerialError::QueueClosed,
            })
    }

    /// 切换 CIAS 透传；active=true 后只分发 CIAS 帧，false 恢复文本+AT 混流。
    pub fn set_passthrough(&self, active: bool) -> Result<(), SerialError>
    {
        self.ensure_active()?;
        let sender = current_sender(&self.commands)?;
        sender
            .send(Command::SetPassthrough(active))
            .map_err(|_| SerialError::QueueClosed)
    }

    /// 查询当前快照；返回端口、连接、日志路径和透传标志的一致副本。
    pub fn query(&self) -> SerialStatus
    {
        lock_status(&self.status).clone()
    }
}

impl SerialController
{
    /// 建立控制器；ui/dropped_logs 来自统一事件总线，启动前不访问硬件。
    pub fn new(ui: Sender<UiEvent>, dropped_logs: Arc<AtomicU64>) -> Self
    {
        Self {
            ui,
            dropped_logs,
            response_specs: Arc::new(RwLock::new(BTreeMap::new())),
            status: Arc::new(Mutex::new(SerialStatus::default())),
            commands: Arc::new(Mutex::new(None)),
            at_subscribers: Arc::new(Mutex::new(Subscribers::default())),
            cias_subscribers: Arc::new(Mutex::new(Subscribers::default())),
            worker: None,
        }
    }

    /// 向当前串口线程提交已显示的工具提示；lines 为按时间排列的正文，失败返回未入队行数和原因。
    pub(crate) fn record_monitor(&self, lines: Vec<String>) -> Result<(), (usize, SerialError)>
    {
        let Some(worker) = &self.worker else // 停止记录后不再写上一份文件。
        {
            return Ok(());
        };
        let mut pending = lines.into_iter(); // 转移正文所有权，不再次复制文本。
        while pending.len() > 0
        {
            let batch: Vec<_> = pending.by_ref().take(32).collect(); // 每个命令最多 32 行，限制排队内存和一次写盘工作量。
            let remaining = pending.len() + batch.len(); // 入队失败时包括本批和所有后续行。
            if let Err(error) = worker.commands.try_send(Command::RecordMonitor(batch)) // 不让磁盘或串口命令拥塞阻塞窗口。
            {
                let reason = match error // 满队列和已经退出的写者分别报告。
                {
                    crossbeam_channel::TrySendError::Full(_) => SerialError::QueueFull,
                    crossbeam_channel::TrySendError::Disconnected(_) => SerialError::QueueClosed,
                };
                return Err((remaining, reason));
            }
        }
        Ok(())
    }

    /// 取得可克隆发送入口；返回共享当前命令端，旧 worker 停止后自动失效。
    pub fn send_handle(&self) -> SerialSendHandle
    {
        SerialSendHandle {
            commands: self.commands.clone(),
            status: self.status.clone(),
        }
    }

    /// 启动监视；config 为端口和日志参数，已启动时保留原配置并直接成功。
    pub fn start(&mut self, config: SerialConfig) -> Result<(), SerialError>
    {
        if lock_status(&self.status).active
        {
            return Ok(());
        }
        self.validate_config(&config)?;
        let log =
            RotatingLog::create(&config.log_dir).map_err(|error| SerialError::Log(error.to_string()))?;
        self.prepare_status(&config, log.path().to_path_buf());
        let args = self.worker_args(config, log);
        match worker::spawn(args)
        {
            Ok(handle) =>
            {
                self.set_current_sender(handle.commands.clone());
                self.worker = Some(handle);
                Ok(())
            }
            Err(error) =>
            {
                lock_status(&self.status).active = false;
                Err(SerialError::Thread(error.to_string()))
            }
        }
    }

    /// 检查启动参数；config 为调用方配置，非法时不创建文件和线程。
    fn validate_config(&self, config: &SerialConfig) -> Result<(), SerialError>
    {
        if config.port.trim().is_empty()
        {
            return Err(SerialError::EmptyPort);
        }
        if config.baud == 0
        {
            return Err(SerialError::InvalidBaud);
        }
        Ok(())
    }

    /// 写入启动前快照；config/log_path 已检查，worker 启动后接管连接字段。
    fn prepare_status(&self, config: &SerialConfig, log_path: PathBuf)
    {
        let mut status = lock_status(&self.status);
        status.active = true;
        status.connected = false;
        status.port = config.port.clone();
        status.baud = config.baud;
        status.log_path = Some(log_path);
        status.passthrough = false;
    }

    /// 收集 worker 参数；config/log 为本次资源，返回可移动到新线程的参数包。
    fn worker_args(&self, config: SerialConfig, log: RotatingLog) -> WorkerArgs
    {
        WorkerArgs {
            config,
            ui: self.ui.clone(),
            dropped_logs: self.dropped_logs.clone(),
            response_specs: self.response_specs.clone(),
            status: self.status.clone(),
            at_subscribers: self.at_subscribers.clone(),
            cias_subscribers: self.cias_subscribers.clone(),
            log,
        }
    }

    /// 更新当前命令端；sender 为新 worker 的发送端，旧 handle 随即看到新 worker。
    fn set_current_sender(&self, sender: Sender<Command>)
    {
        *self.commands.lock().unwrap_or_else(|error| error.into_inner()) = Some(sender);
    }

    /// 停止监视并等待线程退出；重复调用直接返回，无返回值。
    pub fn stop(&mut self)
    {
        if let Some(worker) = self.worker.take()
        {
            let _ = worker.commands.send(Command::Stop);
            let deadline = std::time::Instant::now() + std::time::Duration::from_millis(1500);
            while !worker.join.is_finished() && std::time::Instant::now() < deadline
            {
                std::thread::sleep(std::time::Duration::from_millis(10));
            }
            let _ = worker.join.join();
        }
        *self.commands.lock().unwrap_or_else(|error| error.into_inner()) = None;
        let mut status = lock_status(&self.status);
        status.active = false;
        status.connected = false;
        status.passthrough = false;
    }

    #[allow(dead_code)]
    /// 发送原始字节；data 为有上限的一条请求，默认按 HEX 显示。
    pub fn send(&self, data: Vec<u8>) -> Result<(), SerialError>
    {
        self.send_handle().send(data)
    }

    /// 发送并指定完整显示；data/display 交给当前唯一 worker。
    pub fn send_display(&self, data: Vec<u8>, display: String) -> Result<(), SerialError>
    {
        self.send_handle().send_display(data, display)
    }

    #[allow(dead_code)]
    /// 切换 CIAS 透传；active 含义与 send_handle 同名方法一致。
    pub fn set_passthrough(&self, active: bool) -> Result<(), SerialError>
    {
        self.send_handle().set_passthrough(active)
    }

    /// 查询当前快照；返回值与全部克隆 send handle 看到的状态一致。
    pub fn query(&self) -> SerialStatus
    {
        self.send_handle().query()
    }

    /// 更新回包名称与 fmt；已运行的 worker 会在下一帧读取新表。
    pub fn set_response_specs(
        &self,
        specs: std::collections::HashMap<u16, crate::commands::ResponseSpec>,
    ) {
        *self.response_specs.write().unwrap_or_else(|error| error.into_inner()) =
            specs.into_iter().collect();
    }

    /// 订阅全部 AT 帧；返回独立有界通道，多个订阅者互不争抢同一帧。
    pub fn subscribe_at(&self) -> FrameSubscription<AtFrame>
    {
        let mut subscribers = self
            .at_subscribers
            .lock()
            .unwrap_or_else(|error| error.into_inner());
        subscribers.subscribe(crate::serial::events::AT_SUBSCRIPTION_CAPACITY)
    }

    /// 订阅 CIAS OTA 响应；返回独立有界通道，仅在透传模式收到帧。
    pub fn subscribe_cias(&self) -> FrameSubscription<CiasFrame>
    {
        let mut subscribers = self
            .cias_subscribers
            .lock()
            .unwrap_or_else(|error| error.into_inner());
        subscribers.subscribe(crate::serial::events::CIAS_SUBSCRIPTION_CAPACITY)
    }

    /// 停止并 join 唯一 worker；无返回值，Drop 也调用此入口。
    pub fn shutdown(&mut self)
    {
        self.stop();
    }
}

impl Drop for SerialController
{
    /// 销毁控制器前关闭 worker，防止后台线程越过控制器存活。
    fn drop(&mut self)
    {
        self.shutdown();
    }
}

#[cfg(test)]
mod tests
{
    use super::*;
    use crate::events::EventBus;

    #[test]
    fn cloned_send_handles_share_queue_and_preserve_display()
    {
        let bus = EventBus::new();
        let controller = SerialController::new(bus.sender(), bus.dropped_counter());
        let (sender, receiver) = crossbeam_channel::bounded(2);
        controller.set_current_sender(sender);
        lock_status(&controller.status).active = true;
        let first = controller.send_handle();
        let second = first.clone();
        first
            .send_display(b"AT".to_vec(), "PC-TX> AT".to_string())
            .unwrap();
        second.send(vec![0x41]).unwrap();
        let first_command = receiver.recv().unwrap();
        let second_command = receiver.recv().unwrap();
        assert!(matches!(first_command, Command::Send { data, display }
            if data == b"AT" && display.as_deref() == Some("PC-TX> AT")));
        assert!(matches!(second_command, Command::Send { data, display: None } if data == [0x41]));
    }

    /// 单格命令队列模拟拥塞；无参数，检查已入队顺序、未入队数和无会话时不写文件。
    #[test]
    fn monitor_batch_reports_only_unqueued_lines()
    {
        let bus = EventBus::new(); // 只提供测试用界面通道。
        let mut controller = SerialController::new(bus.sender(), bus.dropped_counter()); // 不启动串口。
        assert!(controller.record_monitor(vec!["没有会话".into()]).is_ok());
        let (sender, receiver) = crossbeam_channel::bounded(1); // 第一批入队后没有空间。
        controller.worker = Some(WorkerHandle { commands: sender, join: std::thread::spawn(|| {}) });
        let texts: Vec<_> = (0..70).map(|i| i.to_string()).collect(); // 跨过第一个 32 行小批。
        assert!(matches!(controller.record_monitor(texts), Err((38, SerialError::QueueFull))));
        let Command::RecordMonitor(first) = receiver.recv().unwrap() else { panic!("工具提示不能变成串口发送"); };
        assert_eq!(first, (0..32).map(|i| i.to_string()).collect::<Vec<_>>());
        drop(receiver);
        assert!(matches!(controller.record_monitor(vec!["已退出".into()]), Err((1, SerialError::QueueClosed))));
    }

    #[test]
    fn inactive_handle_rejects_send_without_hardware()
    {
        let bus = EventBus::new();
        let controller = SerialController::new(bus.sender(), bus.dropped_counter());
        assert!(matches!(
            controller.send_handle().send(vec![1]),
            Err(SerialError::NotStarted)
        ));
        assert!(!controller.query().active);
    }
}
