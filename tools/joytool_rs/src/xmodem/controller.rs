/* ========================== XModem 控制器框架卡 ==========================
 * 职责：向主程序提供 open/close/stop/shutdown、故障触发和按钮查询。
 *
 *   来源（入口 4）               关键链路（本模块）                    去向（出口 3）
 * ① open ──► 停旧 worker ─► 开独立串口/新 bin ─► spawn_worker ─► 自动接收
 * ② close/stop/shutdown ─► 代际加一 ─► cancel+join ─► 文件与串口关闭
 * ③ 故障按钮 ──► WorkerHandle::trigger_fault ─► worker 命令队列 ─► 故障注入
 * ④ 状态查询 ──► XmodemController::snapshot ─► running/completed/open + 按钮
 *
 * [前置条件] 同一控制器只有一路 worker；open 会替换仍未关闭的旧 worker
 * 时序：open → 新代际/新文件 → 自动接收；close → 旧事件失效 → 等待线程退出
 * ==================================================================== */

use std::fs::File;
use std::io;
use std::path::{Path, PathBuf};
use std::sync::Mutex;

use crossbeam_channel::Sender;
use serialport::SerialPort;

use crate::events::UiEvent;
use crate::xmodem::fault::{XmodemButtonState, XmodemFault};
use crate::xmodem::report::Generation;
use crate::xmodem::worker::{spawn_worker, WorkerHandle, XmodemSnapshot};

const SERIAL_READ_TIMEOUT_MS: u64 = 200;

/// MCU XMODEM 控制器；所有控件交互由主程序负责，本类型不访问 GUI。
pub struct XmodemController
{
    bus: Sender<UiEvent>, /* XModem 日志与任务事件通道 */
    generation: Generation, /* 防止旧 worker 上报的编号 */
    worker: Mutex<Option<WorkerHandle>>, /* 当前或最近关闭的第二路串口 worker */
}

fn serial_error(error: serialport::Error) -> io::Error
{
    io::Error::new(io::ErrorKind::Other, error)
}

fn open_serial(port_name: &str, baud: u32) -> io::Result<Box<dyn SerialPort>>
{
    let mut port = serialport::new(port_name, baud)
        .timeout(std::time::Duration::from_millis(SERIAL_READ_TIMEOUT_MS))
        .open()
        .map_err(serial_error)?;
    port.write_data_terminal_ready(false).map_err(serial_error)?;
    port.write_request_to_send(false).map_err(serial_error)?;
    Ok(port)
}

/// 在 log_dir 创建 MCU 接收文件，返回独占句柄及实际路径；文件名使用本地时间。
fn create_output_file(log_dir: &Path) -> io::Result<(File, PathBuf)>
{
    let name = format!("mcu_fw_{}.bin", chrono::Local::now().format("%Y%m%d_%H%M%S")); // 与上位机日志使用相同本地时区。
    crate::paths::create_output(&log_dir.join(name))
}

impl XmodemController
{
    /// 建立控制器；bus 来自 EventBus::sender，尚未打开串口。
    pub fn new(bus: Sender<UiEvent>) -> Self
    {
        Self {
            bus,
            generation: Generation::new(),
            worker: Mutex::new(None),
        }
    }

    fn lock_worker(&self) -> std::sync::MutexGuard<'_, Option<WorkerHandle>>
    {
        self.worker.lock().unwrap_or_else(|error| error.into_inner())
    }

    /// 先作废旧代际再关闭 worker；保留已关闭句柄供主线程查询 Closed。
    fn stop_locked(&self, worker: &mut Option<WorkerHandle>)
    {
        self.generation.next();
        if let Some(active) = worker.as_mut()
        {
            active.stop();
        }
    }

    /// 打开独立串口并自动接收；旧 worker 会先关闭，失败时不会留下新 worker。
    pub fn open(&self, port: &str, baud: u32, log_dir: impl AsRef<Path>) -> io::Result<()>
    {
        let mut current = self.lock_worker();
        self.stop_locked(&mut current);
        let generation_id = self.generation.next();
        let serial = open_serial(port, baud)?;
        let (file, output_path) = create_output_file(log_dir.as_ref())?;
        let worker = spawn_worker(
            serial,
            file,
            output_path,
            self.bus.clone(),
            self.generation.clone(),
            generation_id,
        )?;
        *current = Some(worker);
        Ok(())
    }

    /// 停止接收并关闭第二路串口；已经写入的 bin 文件保留。
    pub fn close(&self)
    {
        let mut current = self.lock_worker();
        self.stop_locked(&mut current);
    }

    /// “停止接收”按钮语义与 close 相同。
    pub fn stop(&self)
    {
        self.close();
    }

    /// 应用退出时调用；重复调用不会产生事件或错误。
    pub fn shutdown(&self)
    {
        self.close();
    }

    /// 返回一次性状态快照；Done 表示任务完成或失败但串口尚未关闭。
    pub fn snapshot(&self) -> XmodemSnapshot
    {
        self.lock_worker()
            .as_ref()
            .map_or_else(XmodemSnapshot::default, WorkerHandle::snapshot)
    }

    /// 返回第二路串口是否仍打开；Running 和 Done 都返回 true。
    pub fn is_open(&self) -> bool
    {
        self.snapshot().open()
    }

    /// 查询停止键和六个故障按钮；未打开或已完成时全部禁用并清零。
    pub fn button_state(&self) -> XmodemButtonState
    {
        self.snapshot().buttons
    }

    /// 触发故障按钮；持续故障再次触发即恢复，返回命令是否被接受。
    pub fn trigger_fault(&self, fault: XmodemFault) -> bool
    {
        self.lock_worker()
            .as_ref()
            .is_some_and(|worker| worker.trigger_fault(fault))
    }
}

impl Drop for XmodemController
{
    fn drop(&mut self)
    {
        self.close();
    }
}
