/* ========================== 串口 worker 框架卡 ==========================
 * 职责：单线程独占串口，串行处理控制、write_all、读取、协议分发和日志。
 *
 * 来源（入口 3）          关键链路（本模块）                    去向（出口 4）
 * ① Command 队列 ─► drain_commands ─► send_bytes/set_passthrough ─► SerialPort
 * ② SerialPort RX ─► read_chunk ─► AtStreamDecoder/CiasDecoder ─► UI/订阅/日志
 * ③ 每秒重连 ─► open_if_due ─[port=None]─► open_port ─► Connected/Waiting
 *
 * [前置条件] SerialPort、两个解码器和日志只在本线程访问；任何发送都不另开线程
 * 时序：排空命令 → 打开或读取 → 分发完整事件 → Stop 后 drop 串口并 join
 * ================================================================== */

use crate::events::{SerialEvent, UiEvent, emit_log};
use crate::serial::controller::{COMMAND_CAPACITY, SerialConfig, SerialStatus};
use crate::serial::events::{Subscribers, at_display, emit_at, emit_serial};
use crate::serial::log::{RotatingLog, parse_level, strip_ansi};
use crate::serial::ports::open_port;
use chrono::Local;
use crossbeam_channel::{Receiver, RecvTimeoutError, Sender, TryRecvError};
use jproto::at::{AtFrame, AtStreamDecoder, AtStreamEvent};
use jproto::cias::{CiasDecoder, CiasFrame};
use jproto::fmt::hex_upper;
use std::io::{ErrorKind, Write};
use std::sync::atomic::AtomicU64;
use std::sync::{Arc, Mutex};
use std::thread::{self, JoinHandle};
use std::time::{Duration, Instant};

const IDLE_LOG_NOTICE: Duration = Duration::from_secs(30); // 已连接但没有文本日志时提示一次。
const RECONNECT_INTERVAL: Duration = Duration::from_secs(1);
const FILE_RETRY_INTERVAL: Duration = Duration::from_millis(250); // 仅在有新行且磁盘故障时限制重试频率。
const MAX_READ_CHUNK: usize = 16 * 1024;
const MAX_DECODER_BUFFER: usize = 64 * 1024;

/// 串口命令；Send 只携带字节，实际发送顺序由 worker 队列顺序决定。
pub(crate) enum Command
{
    Send
    {
        data: Vec<u8>,
        display: Option<String>,
    },
    RecordMonitor(Vec<String>), // 只按 MON 格式写文件，不发串口，也不回送相同 UI 事件。
    SetPassthrough(bool),
    Stop,
}

/// 启动 worker 的资源包；调用方创建后不再访问日志与状态写端。
pub(crate) struct WorkerArgs
{
    pub config: SerialConfig,
    pub ui: Sender<UiEvent>,
    pub dropped_logs: Arc<AtomicU64>,
    pub response_specs: Arc<std::sync::RwLock<std::collections::BTreeMap<u16, crate::commands::ResponseSpec>>>,
    pub status: Arc<Mutex<SerialStatus>>,
    pub at_subscribers: Arc<Mutex<Subscribers<AtFrame>>>,
    pub cias_subscribers: Arc<Mutex<Subscribers<CiasFrame>>>,
    pub log: RotatingLog,
}

/// controller 等待的命令端和线程句柄。
pub(crate) struct WorkerHandle
{
    pub commands: Sender<Command>,
    pub join: JoinHandle<()>,
}

/// 单 worker 的全部可变状态；字段不离开本线程。
struct Worker
{
    config: SerialConfig,
    ui: Sender<UiEvent>,
    dropped_logs: Arc<AtomicU64>,
    response_specs: Arc<std::sync::RwLock<std::collections::BTreeMap<u16, crate::commands::ResponseSpec>>>,
    status: Arc<Mutex<SerialStatus>>,
    at_subscribers: Arc<Mutex<Subscribers<AtFrame>>>,
    cias_subscribers: Arc<Mutex<Subscribers<CiasFrame>>>,
    log: RotatingLog,
    commands: Receiver<Command>,
    port: Option<Box<dyn serialport::SerialPort>>,
    at_decoder: AtStreamDecoder,
    cias_decoder: CiasDecoder,
    passthrough: bool,
    waiting_notified: bool,
    retry_at: Instant,
    file_gap: Option<(Instant, u64)>, // 下次允许写文件的时间、连续未确认写入的行数；不缓存原文。
    idle_notice_at: Option<Instant>, // 新连接或新文本行设置到期时间，提示后清空。
}

/// 创建唯一 worker；args 为完整资源，返回命令端和 join 句柄或线程创建错误。
pub(crate) fn spawn(args: WorkerArgs) -> std::io::Result<WorkerHandle>
{
    let (commands, receiver) = crossbeam_channel::bounded(COMMAND_CAPACITY);
    let worker = Worker::new(args, receiver);
    let join = thread::Builder::new()
        .name("joytool-serial".to_string())
        .spawn(move || worker.run())?;
    Ok(WorkerHandle {
        commands,
        join,
    })
}

impl Worker
{
    /// 建立 worker；args/commands 为独占资源，返回尚未开始读写的上下文。
    fn new(args: WorkerArgs, commands: Receiver<Command>) -> Self
    {
        Self {
            config: args.config,
            ui: args.ui,
            dropped_logs: args.dropped_logs,
            response_specs: args.response_specs,
            status: args.status,
            at_subscribers: args.at_subscribers,
            cias_subscribers: args.cias_subscribers,
            log: args.log,
            commands,
            port: None,
            at_decoder: AtStreamDecoder::new(),
            cias_decoder: CiasDecoder::new(),
            passthrough: false,
            waiting_notified: false,
            retry_at: Instant::now(),
            file_gap: None,
            idle_notice_at: None,
        }
    }

    /// 事件消费者目录；反复取命令、打开或读取，Stop 后统一释放资源。
    fn run(mut self)
    {
        while self.drain_commands()
        {
            if self.port.is_none()
            {
                self.open_if_due();
                if self.port.is_none() && !self.wait_before_retry()
                {
                    break;
                }
                continue;
            }
            self.read_and_dispatch();
            if !self.passthrough && self.idle_notice_at.is_some_and(|deadline| Instant::now() >= deadline) // 透传时不生成文本监视提示。
            {
                self.idle_notice_at = None;
                self.write_monitor("… 等待日志打印 (设备已连接, 暂无输出)");
            }
        }
        self.finish();
    }

    /// 排空已排队命令；返回 false 表示 Stop 或控制端已经断开。
    fn drain_commands(&mut self) -> bool
    {
        loop
        {
            match self.commands.try_recv()
            {
                Ok(command) =>
                {
                    if !self.execute_command(command)
                    {
                        return false;
                    }
                }
                Err(TryRecvError::Empty) => return true,
                Err(TryRecvError::Disconnected) => return false,
            }
        }
    }

    /// 等待到下次重连或新命令；返回 false 表示应退出，避免每秒轮询阻塞关闭。
    fn wait_before_retry(&mut self) -> bool
    {
        let timeout = self.retry_at.saturating_duration_since(Instant::now());
        match self.commands.recv_timeout(timeout)
        {
            Ok(command) => self.execute_command(command),
            Err(RecvTimeoutError::Timeout) => true,
            Err(RecvTimeoutError::Disconnected) => false,
        }
    }

    /// 分派一条命令；command 为控制或发送请求，返回是否继续运行。
    fn execute_command(&mut self, command: Command) -> bool
    {
        match command
        {
            Command::Send {
                data,
                display,
            } => self.send_bytes(data, display),
            Command::RecordMonitor(lines) =>
            {
                for text in lines // 同批按界面顺序写入，沿用磁盘错误计数和限频重试。
                {
                    self.append_file(&text, true);
                }
            }
            Command::SetPassthrough(active) => self.change_passthrough(active),
            Command::Stop => return false,
        }
        true
    }

    /// 到达重连时间才打开；无返回值，失败时间戳保证相邻尝试至少间隔一秒。
    fn open_if_due(&mut self)
    {
        if self.port.is_some() || Instant::now() < self.retry_at
        {
            return;
        }
        let config = &self.config;
        match open_port(&config.port, config.baud, config.reset_on_connect)
        {
            Ok(port) => self.open_succeeded(port),
            Err(_) => self.open_failed(),
        }
    }

    /// 记录打开成功；port 为新独占句柄，发送 Connected 并清空旧解析字节。
    fn open_succeeded(&mut self, port: Box<dyn serialport::SerialPort>)
    {
        self.port = Some(port);
        self.idle_notice_at = Some(Instant::now() + IDLE_LOG_NOTICE);
        self.reset_decoders();
        self.waiting_notified = false;
        self.update_connection(true);
        let message = format!("=== 已连接 {} @ {} ===", self.config.port, self.config.baud);
        self.write_monitor(&message);
        let event = SerialEvent::Connected {
            port: self.config.port.clone(),
            baud: self.config.baud,
        };
        emit_serial(&self.ui, event);
    }

    /// 记录打开失败；只首次提示等待，并把下次尝试安排到一秒后。
    fn open_failed(&mut self)
    {
        self.retry_at = Instant::now() + RECONNECT_INTERVAL;
        self.update_connection(false);
        if self.waiting_notified
        {
            return;
        }
        self.waiting_notified = true;
        let event = SerialEvent::Waiting {
            port: self.config.port.clone(),
        };
        emit_serial(&self.ui, event);
        let message = format!("… 等待设备 {} 上线 (插入/上电即自动连接)", self.config.port);
        self.write_monitor(&message);
    }

    /// 读取当前可用字节；无数据时短等首字节，错误时关闭并进入重连。
    fn read_and_dispatch(&mut self)
    {
        match self.read_chunk()
        {
            Ok(data) =>
            {
                if !data.is_empty()
                {
                    self.dispatch_bytes(&data);
                }
            }
            Err(_) => self.disconnect(),
        }
    }

    /// 从独占串口读一块；返回已读字节，超时空块，系统错误为字符串。
    fn read_chunk(&mut self) -> Result<Vec<u8>, String>
    {
        let port = self.port.as_mut().ok_or_else(|| "串口未打开".to_string())?;
        let waiting = port.bytes_to_read().map_err(|error| error.to_string())? as usize;
        let size = if waiting == 0
        {
            1
        }
        else
        {
            waiting.min(MAX_READ_CHUNK)
        };
        let mut data = vec![0; size];
        match port.read(&mut data)
        {
            Ok(count) =>
            {
                data.truncate(count);
                Ok(data)
            }
            Err(error) if matches!(error.kind(), ErrorKind::TimedOut | ErrorKind::WouldBlock) =>
            {
                Ok(Vec::new())
            }
            Err(error) => Err(error.to_string()),
        }
    }

    /// 按当前模式分派字节；data 为任意分片，不假设帧或文本行边界。
    fn dispatch_bytes(&mut self, data: &[u8])
    {
        if self.passthrough
        {
            self.dispatch_cias(data);
        }
        else
        {
            self.dispatch_at(data);
        }
    }

    /// 分发文本+AT 混流；data 为串口分片，长残行超限后强制输出以限制内存。
    fn dispatch_at(&mut self, data: &[u8])
    {
        let events = self.at_decoder.push(data);
        for event in events
        {
            self.handle_at_event(event);
        }
        if self.at_decoder.buffered_len() > MAX_DECODER_BUFFER
        {
            if let Some(event) = self.at_decoder.finish()
            {
                self.handle_at_event(event);
            }
        }
    }

    /// 分发一个混流事件；event 为完整文本行或已校验 AT 帧。
    fn handle_at_event(&mut self, event: AtStreamEvent)
    {
        match event
        {
            AtStreamEvent::TextLine(raw) => self.write_device_line(&raw),
            AtStreamEvent::Frame(frame) => self.publish_at(frame),
        }
    }

    /// 分发 CIAS 帧；data 为透传分片，异常积压时重建解码器限制内存。
    fn dispatch_cias(&mut self, data: &[u8])
    {
        let frames = self.cias_decoder.push(data);
        for frame in frames
        {
            self.publish_cias(frame);
        }
        if self.cias_decoder.buffered_len() > MAX_DECODER_BUFFER
        {
            self.cias_decoder = CiasDecoder::new();
        }
    }

    /// 文本行写文件并投 UI；raw 不含 LF，解码失败字节按 U+FFFD 替换。
    fn write_device_line(&mut self, raw: &[u8])
    {
        self.idle_notice_at = Some(Instant::now() + IDLE_LOG_NOTICE);
        let decoded = String::from_utf8_lossy(raw);
        let text = strip_ansi(&decoded);
        let level = parse_level(&text);
        self.append_file(&text, false);
        emit_log(&self.ui, &self.dropped_logs, level, text, false);
    }

    /// AT 帧写 MON 文件、发可靠 UI 事件并广播；frame 为已校验协议对象。
    fn publish_at(&mut self, frame: AtFrame)
    {
        let display = {
            let specs = self.response_specs.read().unwrap_or_else(|error| error.into_inner());
            at_display(&frame, &specs)
        };
        self.append_file(&display, true);
        emit_at(&self.ui, &frame, display);
        let mut subscribers = self
            .at_subscribers
            .lock()
            .unwrap_or_else(|error| error.into_inner());
        subscribers.publish(frame);
    }

    /// CIAS 帧只广播给订阅者；frame 为 jproto 筛出的 OTA 响应。
    fn publish_cias(&mut self, frame: CiasFrame)
    {
        let mut subscribers = self
            .cias_subscribers
            .lock()
            .unwrap_or_else(|error| error.into_inner());
        subscribers.publish(frame);
    }

    /// 串行 write_all；data/display 为字节和调用方显示，实际结果经 SendComplete 返回。
    fn send_bytes(&mut self, data: Vec<u8>, display: Option<String>)
    {
        let Some(port) = self.port.as_mut()
        else
        {
            self.complete_send(false, "!! 未连接, 无法发送".to_string());
            return;
        };
        let display = display.unwrap_or_else(|| format!("PC-TX> {}", hex_upper(&data)));
        match port.write_all(&data)
        {
            Ok(()) => self.complete_send(true, display),
            Err(error) =>
            {
                self.complete_send(false, format!("!! 发送失败: {error}"));
                self.disconnect();
            }
        }
    }

    /// 上报实际发送结果；ok/message 分别表示 write_all 结果和 PC-TX/错误文本。
    fn complete_send(&mut self, ok: bool, message: String)
    {
        self.append_file(&message, true);
        emit_serial(
            &self.ui,
            SerialEvent::SendComplete {
                ok,
                message,
            },
        );
    }

    /// 切换透传解析；active 为目标模式，未连接时不改变解析状态。
    fn change_passthrough(&mut self, active: bool)
    {
        if self.port.is_none()
        {
            self.complete_send(false, "!! 未连接, 无法切换透传".to_string());
            return;
        }
        self.passthrough = active;
        self.reset_decoders();
        self.update_connection(true);
    }

    /// 清空两种解析器的跨连接字节；无参数、无返回值。
    fn reset_decoders(&mut self)
    {
        self.at_decoder = AtStreamDecoder::new();
        self.cias_decoder = CiasDecoder::new();
    }

    /// 更新连接快照；connected 为当前句柄情况，透传值取自唯一 worker。
    fn update_connection(&self, connected: bool)
    {
        let mut status = self.status.lock().unwrap_or_else(|error| error.into_inner());
        status.connected = connected;
        status.passthrough = self.passthrough;
    }

    /// 工具提示写 >>> 文件并投 MON UI；text 为不带时间戳的一行。
    fn write_monitor(&mut self, text: &str)
    {
        self.append_file(text, true);
        emit_log(&self.ui, &self.dropped_logs, "MON", text.to_string(), false);
    }

    /// 只写日志文件；text/monitor 为正文和前缀选择，失败只投 UI 避免递归写文件。
    fn append_file(&mut self, text: &str, monitor: bool)
    {
        if let Some((retry_at, missed)) = &mut self.file_gap // 磁盘尚未恢复才检查重试时间，正常日志无额外读钟。
        {
            if Instant::now() < *retry_at // 同一故障期间仍显示原行，只累计未写入文件的行数。
            {
                *missed = missed.saturating_add(1);
                return;
            }
        }
        match self.log.append_line(text, monitor, Local::now())
        {
            Ok(()) =>
            {
                if let Some((_, missed)) = self.file_gap.take() // 首条成功写入的行结束本次故障。
                {
                    let message = format!("串口日志已恢复写入；此前 {missed} 行未确认写入文件"); // 不承诺补写未缓存的行。
                    emit_log(&self.ui, &self.dropped_logs, "MON", message, false);
                }
            }
            Err(error) =>
            {
                let retry_at = Instant::now() + FILE_RETRY_INTERVAL; // 仅后续输入触发重试，不设定时器。
                match &mut self.file_gap
                {
                    Some((deadline, missed)) =>
                    {
                        *deadline = retry_at;
                        *missed = missed.saturating_add(1);
                    }
                    None =>
                    {
                        self.file_gap = Some((retry_at, 1));
                        let message = format!("!! 写入串口日志失败: {error}；界面继续接收，文件可能缺行"); // 每段故障只提示一次。
                        emit_log(&self.ui, &self.dropped_logs, "MON", message, false);
                    }
                }
            }
        }
    }

    /// 处理掉线；关闭句柄、退出透传并提示，下一次循环立即尝试重连。
    fn disconnect(&mut self)
    {
        self.port.take();
        self.idle_notice_at = None;
        self.passthrough = false;
        self.reset_decoders();
        self.retry_at = Instant::now();
        self.waiting_notified = false;
        self.update_connection(false);
        self.write_monitor("=== 工具已断开连接 (设备掉线/拔出), 正在等待重连… ===");
        emit_serial(&self.ui, SerialEvent::Disconnected);
    }

    /// 停止 worker；释放串口，写停止快照并可靠通知 Stopped。
    fn finish(mut self)
    {
        self.port.take();
        self.passthrough = false;
        {
            let mut status = self.status.lock().unwrap_or_else(|error| error.into_inner());
            status.active = false;
            status.connected = false;
            status.passthrough = false;
        }
        if let Some((deadline, _)) = &mut self.file_gap // 即将结束会话，允许停止提示做最后一次写入尝试。
        {
            *deadline = Instant::now();
        }
        self.write_monitor("=== 已停止监视 ===");
        if let Some((_, missed)) = self.file_gap // 最后一次仍失败，不让用户误以为文件已补全。
        {
            let message = format!("!! 已停止记录；共有 {missed} 行未确认写入串口日志文件"); // 汇总包含最后的停止提示。
            emit_log(&self.ui, &self.dropped_logs, "MON", message, false);
        }
        emit_serial(&self.ui, SerialEvent::Stopped);
    }
}

#[cfg(test)]
mod tests
{
    use super::*;
    use std::fs::{self, OpenOptions};
    use std::os::windows::fs::OpenOptionsExt;
    use winapi::um::winnt::{FILE_SHARE_READ, FILE_SHARE_WRITE};

    /// 无设备注入一批文本；无参数，检查落盘受阻时原始行照常进界面，恢复提示只报一次。
    #[test]
    fn locked_log_burst_keeps_device_events_and_reports_a_single_gap()
    {
        let dir = tempfile::tempdir().unwrap(); // 每次只锁测试目录内的文件。
        let path = dir.path().join("serial.log"); // 当前日志最多容纳一条测试行。
        let (ui, events) = crossbeam_channel::bounded(512); // 容量足够容纳旧实现的重复错误，用于实际计数。
        let (_commands, receiver) = crossbeam_channel::bounded(1); // 不启动命令循环，也不打开任何端口。
        let args = WorkerArgs {
            config: SerialConfig::default(),
            ui,
            dropped_logs: Default::default(),
            response_specs: Default::default(),
            status: Default::default(),
            at_subscribers: Default::default(),
            cias_subscribers: Default::default(),
            log: RotatingLog::with_limit(path.clone(), 23, 2).unwrap(),
        }; // 直接驱动与串口读线程相同的文本分发入口。
        let mut worker = Worker::new(args, receiver); // 唯一日志写者。
        worker.write_device_line(b"start");
        let reader = OpenOptions::new().read(true).share_mode(FILE_SHARE_READ | FILE_SHARE_WRITE)
            .open(&path).unwrap(); // 查看器不允许改名。
        for _ in 0..128 // 文件受阻期间仍须把每条原文发给界面。
        {
            worker.write_device_line(b"burst");
        }
        drop(reader);
        thread::sleep(Duration::from_millis(300)); // 等待失败后的短暂磁盘重试间隔，不模拟设备时序。
        worker.write_device_line(b"end");
        let mut raw = Vec::new(); // 实际送入 UI 队列的设备行。
        let mut notices = Vec::new(); // 实际送入 UI 队列的文件告警和恢复提示。
        for event in events.try_iter()
        {
            match event
            {
                UiEvent::Serial(SerialEvent::Log { level: "RAW", text, record: false }) => raw.push(text),
                UiEvent::Serial(SerialEvent::Log { level: "MON", text, record: false }) => notices.push(text),
                _ => panic!("此用例只应收到日志行"),
            }
        }
        assert_eq!(raw.len(), 130);
        assert_eq!(raw[0], "start");
        assert!(raw[1..129].iter().all(|text| text == "burst"));
        assert_eq!(raw[129], "end");
        assert_eq!(notices.len(), 2, "同一故障只需一次告警和一次恢复提示");
        assert!(notices[0].contains("写入串口日志失败"));
        assert!(notices[1].contains("恢复") && notices[1].contains("128"));
        assert!(fs::read_to_string(&path).unwrap().ends_with(" end\n"));
        assert!(fs::read_to_string(dir.path().join("serial.log.1")).unwrap().ends_with(" start\n"));
    }
}
