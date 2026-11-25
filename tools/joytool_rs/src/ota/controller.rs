/* ========================== OTA 控制框架卡 ==========================
 * 职责：检查文件与连接，管理唯一升级线程，并提供取消和关闭入口。
 *
 *   来源（入口 5）             关键链路（本模块）                    去向（出口 2）
 * ① start(path) ─► OtaJob ─► thread::Builder ─► worker 读文件/检查
 * ② cancel ─► AtomicBool ─[正在运行]─► worker 检查点
 * ③ is_running ─► AtomicBool ─► 调用方只读结果
 * ④ shutdown ─► cancel + join ─► 线程与最终事件全部结束
 * ⑤ SendComplete ─► on_send_complete ─► transport 写线回执 ─► worker
 *
 * [前置条件] 文件检查失败也由 worker 发最终 Task；start 先 join 旧句柄
 * ==================================================================== */

use crate::events::UiEvent;
use crate::ota::transport::{OtaTransport, SerialOtaTransport};
use crate::ota::worker::{self, OtaJob, OtaTiming, DATA_ATTEMPTS};
use crate::serial::SerialController;
use crossbeam_channel::Sender;
use std::error::Error;
use std::fmt::{Display, Formatter};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;
use std::thread::{self, JoinHandle};

/// 启动或升级过程中的明确错误；后台错误也会作为最终 Task 文案上报。
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Us673OtaError
{
    AlreadyRunning,
    NotConnected,
    ReadFile(String),
    EmptyFirmware,
    FirmwareTooLarge { actual: usize, maximum: usize },
    Thread(String),
    EnterBridge(String),
    StartTimeout,
    RetryExhausted { sequence: usize },
    DeviceFail,
    FinishFailed(String),
    Cancelled,
    Protocol(String),
    Transport(String),
}

/// US673 控制器拥有线程句柄；共享字段只保存运行与取消两个事实。
pub struct Us673OtaController
{
    ui: Sender<UiEvent>,
    transport: Arc<dyn OtaTransport>,
    running: Arc<AtomicBool>,
    cancel: Arc<AtomicBool>,
    timing: OtaTiming,
    worker: Option<JoinHandle<()>>,
}

impl Display for Us673OtaError
{
    /// 把错误变成状态区文字；output 为目标，返回格式结果。
    fn fmt(&self, output: &mut Formatter<'_>) -> std::fmt::Result
    {
        match self
        {
            Self::AlreadyRunning => write!(output, "US673 升级正在运行"),
            Self::NotConnected => write!(output, "!! 未连接, 无法升级 US673"),
            Self::ReadFile(message) => write!(output, "读文件失败: {message}"),
            Self::EmptyFirmware => write!(output, "固件为空"),
            Self::FirmwareTooLarge { actual, maximum } =>
            {
                write!(output, "固件 {actual}B 超上限 {maximum}B")
            }
            Self::Thread(message) => write!(output, "创建 US673 升级线程失败: {message}"),
            Self::EnterBridge(message) => write!(output, "进入桥接失败: {message}"),
            Self::StartTimeout => write!(output, "OTA_START 无响应 (桥接/US673 未就绪)"),
            Self::RetryExhausted { sequence } =>
            {
                write!(output, "seq={sequence} 重试 {DATA_ATTEMPTS} 次失败")
            }
            Self::DeviceFail => write!(output, "US673 报告 FAIL"),
            Self::FinishFailed(response) => write!(output, "升级失败/超时 (resp={response})"),
            Self::Cancelled => write!(output, "已取消"),
            Self::Protocol(message) => write!(output, "CIAS 组帧失败: {message}"),
            Self::Transport(message) => write!(output, "透传异常: {message}"),
        }
    }
}

impl Error for Us673OtaError {}

impl Us673OtaController
{
    /// 建立控制器；serial 提供发送与独立 CIAS 订阅，ui 接收 us673 Task 事件。
    pub fn new(serial: &SerialController, ui: Sender<UiEvent>) -> Self
    {
        let transport = Arc::new(SerialOtaTransport::new(serial));
        Self::from_transport(ui, transport, OtaTiming::default())
    }

    /// 用指定边界建立控制器；仅供同 crate 测试替换硬件响应。
    #[cfg(test)]
    pub(crate) fn from_test_transport(
        ui: Sender<UiEvent>,
        transport: Arc<dyn OtaTransport>,
        timing: OtaTiming,
    ) -> Self
    {
        Self::from_transport(ui, transport, timing)
    }

    /// 收集控制器字段；timing 在生产环境使用规格常量。
    fn from_transport(
        ui: Sender<UiEvent>,
        transport: Arc<dyn OtaTransport>,
        timing: OtaTiming,
    ) -> Self
    {
        Self {
            ui,
            transport,
            running: Arc::new(AtomicBool::new(false)),
            cancel: Arc::new(AtomicBool::new(false)),
            timing,
            worker: None,
        }
    }

    /// 后台开始一轮升级；path 由 worker 读取，校验失败也统一发送最终 Task。
    pub fn start(&mut self, path: impl AsRef<Path>) -> Result<(), Us673OtaError>
    {
        self.reap_finished();
        if self.is_running()
        {
            return Err(Us673OtaError::AlreadyRunning);
        }
        if !self.transport.is_connected()
        {
            return Err(Us673OtaError::NotConnected);
        }
        self.cancel.store(false, Ordering::Release);
        self.running.store(true, Ordering::Release);
        let job = self.make_job(path.as_ref().to_path_buf());
        let running = self.running.clone();
        match thread::Builder::new().name("joytool-us673-ota".to_string())
            .spawn(move || worker::run_ota(job, running))
        {
            Ok(handle) =>
            {
                self.worker = Some(handle);
                Ok(())
            }
            Err(error) =>
            {
                self.running.store(false, Ordering::Release);
                Err(Us673OtaError::Thread(error.to_string()))
            }
        }
    }

    /// 请求任意升级阶段取消；重复调用或当前未运行不产生额外事件。
    pub fn cancel(&self)
    {
        if self.is_running()
        {
            self.cancel.store(true, Ordering::Release);
        }
    }

    /// 接收 root 转发的真实写线结果；ok/message 来自串口 SendComplete。
    pub fn on_send_complete(&self, ok: bool, message: String)
    {
        self.transport.complete_send(ok, message);
    }

    /// 返回升级线程是否仍在执行，包含退出桥接的三秒等待。
    pub fn is_running(&self) -> bool
    {
        self.running.load(Ordering::Acquire)
    }

    /// 取消并等待线程退出；返回前已尝试退出魔术字并恢复文本模式。
    pub fn shutdown(&mut self)
    {
        self.cancel();
        if let Some(worker) = self.worker.take()
        {
            let _ = worker.join();
        }
        self.running.store(false, Ordering::Release);
    }

    /// 收集一轮升级参数；path 的读取与检查由 worker 统一处理。
    fn make_job(&self, path: PathBuf) -> OtaJob
    {
        OtaJob {
            transport: self.transport.clone(),
            path,
            firmware: Vec::new(),
            cancel: self.cancel.clone(),
            ui: self.ui.clone(),
            timing: self.timing,
        }
    }

    /// 回收已结束线程；正在运行时保留句柄，供 shutdown 或下次结束使用。
    fn reap_finished(&mut self)
    {
        if !self.is_running()
        {
            if let Some(worker) = self.worker.take()
            {
                let _ = worker.join();
            }
        }
    }
}

impl Drop for Us673OtaController
{
    /// 销毁前关闭线程，避免后台继续使用事件端和串口句柄。
    fn drop(&mut self)
    {
        self.shutdown();
    }
}

#[cfg(test)]
mod tests
{
    use super::*;
    use crate::events::{EventBus, TaskEvent, UiEvent};
    use crate::ota::protocol::MAX_FIRMWARE_SIZE;
    use crate::ota::protocol::PT_EXIT_MAGIC;
    use crate::ota::transport::mock::MockTransport;
    use std::fs;
    use std::time::{Duration, Instant};

    fn test_path(name: &str) -> PathBuf
    {
        std::env::current_dir().unwrap().join("target")
            .join(format!("joytool-ota-{}-{name}", std::process::id()))
    }

    fn controller(transport: Arc<MockTransport>) -> (Us673OtaController, EventBus)
    {
        let bus = EventBus::new();
        let controller = Us673OtaController::from_test_transport(
            bus.sender(), transport, OtaTiming::test(),
        );
        (controller, bus)
    }

    fn wait_final(controller: &mut Us673OtaController, bus: &EventBus) -> TaskEvent
    {
        let deadline = Instant::now() + Duration::from_secs(2);
        while controller.is_running() && Instant::now() < deadline
        {
            thread::sleep(Duration::from_millis(1));
        }
        assert!(!controller.is_running());
        controller.shutdown();
        bus.receiver().try_iter().find_map(|event| match event
        {
            UiEvent::Task(task) if task.finished.is_some() => Some(task),
            _ => None,
        }).expect("本地检查失败缺少最终 Task")
    }

    fn assert_local_failure(name: &str, contents: Option<Vec<u8>>, error: Us673OtaError)
    {
        let path = test_path(name);
        match contents
        {
            Some(bytes) => fs::write(&path, bytes)
                .unwrap_or_else(|error| panic!("写入测试固件 {} 失败: {error}", path.display())),
            None => { let _ = fs::remove_file(&path); }
        }
        let transport = MockTransport::new();
        let (mut controller, bus) = controller(transport.clone());
        controller.start(&path).unwrap();
        let final_event = wait_final(&mut controller, &bus);
        // 读文件错误含操作系统原文，其余本地错误必须逐字一致。
        if matches!(error, Us673OtaError::ReadFile(_))
        {
            assert!(final_event.message.starts_with("读文件失败: "));
        }
        else
        {
            assert_eq!(final_event.message, error.to_string());
        }
        assert_eq!(final_event.finished, Some(false));
        assert!(!controller.is_running());
        assert_eq!(transport.modes(), [false]);
        assert_eq!(transport.sent().last(), Some(&PT_EXIT_MAGIC.to_vec()));
        let _ = fs::remove_file(path);
    }

    #[test]
    fn start_rejects_disconnected_without_starting_worker()
    {
        let transport = MockTransport::new();
        transport.connected.store(false, Ordering::Release);
        let (mut controller, _bus) = controller(transport.clone());
        assert_eq!(controller.start("unused"), Err(Us673OtaError::NotConnected));
        assert!(!controller.is_running());
        assert!(transport.modes().is_empty());
    }

    #[test]
    fn missing_file_finishes_task_and_attempts_exit_magic()
    {
        assert_local_failure(
            "missing.bin",
            None,
            Us673OtaError::ReadFile("missing".to_string()),
        );
    }

    #[test]
    fn empty_file_finishes_task_and_attempts_exit_magic()
    {
        assert_local_failure("empty.bin", Some(vec![]), Us673OtaError::EmptyFirmware);
    }

    #[test]
    fn oversize_file_finishes_task_and_attempts_exit_magic()
    {
        let size = MAX_FIRMWARE_SIZE + 1;
        assert_local_failure(
            "large.bin",
            Some(vec![0; size]),
            Us673OtaError::FirmwareTooLarge { actual: size, maximum: MAX_FIRMWARE_SIZE },
        );
    }
}
