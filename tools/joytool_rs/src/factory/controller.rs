/* ========================== FactoryController 框架卡 ==========================
 * 职责：管理唯一产测 worker、取消/人工输入、直接复位和 path 配置入口。
 *
 *   来源（入口 5）                    关键链路（本模块）                       去向（出口 3）
 * ① start(ssid,pwd) ─► 校验/连接检查 ─► spawn/run_workflow ─► SerialSendHandle/AT 订阅
 * ② cancel/stop ────► RunControl::cancel ─► worker 检查切片 ─► join/收回订阅
 * ③ manual_result ─► awaiting_manual 检查 ─► manual Sender ─► 回环人工判定
 * ④ reset_now ─────► encode_at_frame(0203) ─► SerialSendHandle::send ─► 设备直接重启
 * ⑤ path + 配置 ───► FactoryConfig::load/save ─► 文件读取/写入 ─► root
 *
 * [前置条件] 独立 AT 订阅由 root 创建；start/stop 需要 &mut self 保证唯一 worker
 * 时序：启动 → 后台五步 → cancel 或直接 finished → stop/join → 下一轮复用订阅
 * ================================================================== */

use super::config::FactoryConfig;
use super::protocol::{AID_RESET, WifiCredentials, WifiError};
use super::runner::{RunChannels, run_workflow};
use super::transport::SerialTransport;
use crate::events::UiEvent;
use crate::serial::{FrameSubscription, SerialSendHandle};
use crossbeam_channel::Sender;
use jproto::at::{AtFrame, encode_at_frame};
use std::error::Error;
use std::fmt::{Display, Formatter};
use std::io;
use std::path::Path;
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, Ordering};
use std::thread::{self, JoinHandle};

const FACTORY_THREAD_NAME: &str = "factory-worker";

/// 控制器调用错误；后台步骤失败通过 UiEvent::Task 上报。
#[derive(Debug)]
pub enum FactoryError
{
    Wifi(WifiError),
    AlreadyRunning,
    NotConnected,
    Send(String),
    Thread(String),
    WorkerStopped,
}

/// 本轮控制端；Sender 可克隆给 UI，Receiver 只移交给 worker。
struct RunControl
{
    cancel: Sender<()>,
    manual: Sender<bool>,
    awaiting_manual: Arc<AtomicBool>,
}

/// 唯一产测控制器；订阅在 worker 结束后随 join 返回，可重复启动。
pub struct FactoryController
{
    serial: SerialSendHandle,
    subscription: Option<FrameSubscription<AtFrame>>,
    ui: Sender<UiEvent>,
    worker: Option<JoinHandle<FrameSubscription<AtFrame>>>,
    control: Option<RunControl>,
}

impl Display for FactoryError
{
    /// 格式化控制错误；output 为目标，返回格式结果。
    fn fmt(&self, output: &mut Formatter<'_>) -> std::fmt::Result
    {
        match self
        {
            Self::Wifi(error) => error.fmt(output),
            Self::AlreadyRunning => write!(output, "产测进行中"),
            Self::NotConnected => write!(output, "串口未连接, 请先在调试界面连接设备"),
            Self::Send(error) => write!(output, "发送失败: {error}"),
            Self::Thread(error) => write!(output, "创建产测 worker 失败: {error}"),
            Self::WorkerStopped => write!(output, "上次产测 worker 异常退出"),
        }
    }
}

impl Error for FactoryError {}

impl From<WifiError> for FactoryError
{
    /// 把参数错误提升为启动错误；error 为 WiFi 校验结果。
    fn from(error: WifiError) -> Self
    {
        Self::Wifi(error)
    }
}

impl FactoryController
{
    /// 建立控制器；serial/ui 来自 root，subscription 必须是独立 AT 订阅。
    pub fn new(
        serial: SerialSendHandle,
        subscription: FrameSubscription<AtFrame>,
        ui: Sender<UiEvent>,
    ) -> Self
    {
        Self {
            serial,
            subscription: Some(subscription),
            ui,
            worker: None,
            control: None,
        }
    }

    /// 从 path 读取 WiFi 配置；失败时返回空配置。
    pub fn load_config(path: &Path) -> FactoryConfig
    {
        FactoryConfig::load(path)
    }

    /// 把 WiFi 配置写入 path；保存失败由 root 写日志，不影响已启动流程。
    pub fn save_config(path: &Path, ssid: &str, password: &str) -> io::Result<()>
    {
        FactoryConfig::save(path, ssid, password)
    }

    /// 返回 worker 是否仍在执行；已自然结束但尚未 join 也算已结束。
    pub fn is_running(&self) -> bool
    {
        self.worker.as_ref().is_some_and(|worker| !worker.is_finished())
    }

    /// 校验并启动唯一产测 worker；ssid/password 按 UTF-8 字节数检查。
    pub fn start(&mut self, ssid: &str, password: &str) -> Result<(), FactoryError>
    {
        let credentials = WifiCredentials::new(ssid, password)?;
        self.reap_finished()?;
        if !self.serial.query().connected
        {
            return Err(FactoryError::NotConnected);
        }
        let subscription = self.subscription.take().ok_or(FactoryError::WorkerStopped)?;
        let (cancel, manual, channels, awaiting_manual) = new_channels();
        let mut transport = SerialTransport::new(self.serial.clone(), subscription);
        let ui = self.ui.clone();
        let worker = thread::Builder::new()
            .name(FACTORY_THREAD_NAME.into())
            .spawn(move ||
            {
                let _ = run_workflow(&mut transport, channels, ui, credentials);
                transport.into_subscription()
            })
            .map_err(|error| FactoryError::Thread(error.to_string()))?;
        self.worker = Some(worker);
        self.control = Some(RunControl {
            cancel,
            manual,
            awaiting_manual,
        });
        Ok(())
    }

    /// 请求取消；只通知 worker，不在 UI 调用栈等待线程退出。
    pub fn cancel(&self)
    {
        if let Some(control) = &self.control
        {
            let _ = control.cancel.try_send(());
        }
    }

    /// 请求停止并 join worker；返回前独立 AT 订阅已放回控制器。
    pub fn stop(&mut self)
    {
        self.cancel();
        if let Some(worker) = self.worker.take()
        {
            if let Ok(subscription) = worker.join()
            {
                self.subscription = Some(subscription);
            }
        }
        self.control = None;
    }

    /// 提交人工判定；仅回环等待期间接受，返回本次结果是否进入 worker 队列。
    pub fn manual_result(&self, passed: bool) -> bool
    {
        let Some(control) = &self.control else
        {
            return false;
        };
        if !control.awaiting_manual.load(Ordering::Acquire)
        {
            return false;
        }
        control.manual.try_send(passed).is_ok()
    }

    /// 直接发送 0203 恢复出厂；不等待回包，也不等待设备重启。
    pub fn reset_now(&self) -> Result<(), FactoryError>
    {
        if self.is_running()
        {
            return Err(FactoryError::AlreadyRunning);
        }
        if !self.serial.query().connected
        {
            return Err(FactoryError::NotConnected);
        }
        let bytes = encode_at_frame(AID_RESET, &[]).map_err(|error| FactoryError::Send(error.to_string()))?;
        self.serial.send(bytes).map_err(|error| FactoryError::Send(error.to_string()))
    }

    /// 回收已自然结束的 worker；正在运行则拒绝新一轮启动。
    fn reap_finished(&mut self) -> Result<(), FactoryError>
    {
        if self.is_running()
        {
            return Err(FactoryError::AlreadyRunning);
        }
        if let Some(worker) = self.worker.take()
        {
            let subscription = worker.join().map_err(|_| FactoryError::WorkerStopped)?;
            self.subscription = Some(subscription);
        }
        self.control = None;
        Ok(())
    }
}

/// 建立一轮取消和人工通道；返回控制端、worker 端及人工等待标志。
fn new_channels() -> (Sender<()>, Sender<bool>, RunChannels, Arc<AtomicBool>)
{
    let (cancel, cancel_receiver) = crossbeam_channel::bounded(1);
    let (manual, manual_receiver) = crossbeam_channel::bounded(1);
    let awaiting_manual = Arc::new(AtomicBool::new(false));
    let channels = RunChannels {
        cancel: cancel_receiver,
        manual: manual_receiver,
        awaiting_manual: awaiting_manual.clone(),
    };
    (cancel, manual, channels, awaiting_manual)
}

impl Drop for FactoryController
{
    /// 销毁前取消并等待 worker，避免后台继续使用 UI 和串口句柄。
    fn drop(&mut self)
    {
        self.stop();
    }
}
