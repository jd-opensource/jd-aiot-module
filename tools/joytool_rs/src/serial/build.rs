/* ========================== 编译烧录框架卡 ==========================
 * 职责：单个子进程执行 ESP-IDF 编译/烧录命令，逐行上报并可靠上报结束状态。
 *
 * 来源（入口 2）          关键链路（本模块）                    去向（出口 2）
 * ① BuildRequest ─► start ─► tool_worker ─► PowerShell/idf.py ─► stdout 逐行事件
 * ② shutdown ─► join ─[子进程已退出]─► 释放 worker ─► 无后台线程
 *
 * [前置条件] 工程目录含 CMakeLists.txt；烧录类命令必须有端口；同时只跑一个任务
 * 时序：构造命令 → CREATE_NO_WINDOW 启动 → 合并输出 → wait → finished(Some(ok))
 * ================================================================== */

use crate::events::{TaskEvent, UiEvent, emit, emit_log};
use crossbeam_channel::Sender;
use std::error::Error;
use std::fmt::{Display, Formatter};
use std::io::{BufRead, BufReader, Read};
use std::path::PathBuf;
use std::process::{Command, Stdio};
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::thread::{self, JoinHandle};

pub const DEFAULT_IDF_PROFILE: &str = r"C:\Espressif\tools\Microsoft.v5.5.4.PowerShell_profile.ps1";
const CREATE_NO_WINDOW: u32 = 0x0800_0000;

/// 三种 ESP-IDF 操作，与 Python 的 build/flash/buildflash 一一对应。
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ToolKind
{
    Build,
    Flash,
    BuildFlash,
}

/// 已通过工程与端口预检的请求；字段仅由构造入口写入。
#[derive(Debug, Clone)]
pub struct BuildRequest
{
    kind: ToolKind, // 控制按钮状态与日志的操作类型。
    project_root: PathBuf, // 已验证包含 CMakeLists.txt 的工作目录。
    command: String, // 预检时构造的 PowerShell 命令，工作线程不再重复构造。
}

/// 启动前的输入错误，不创建子进程。
#[derive(Debug)]
pub enum BuildError
{
    AlreadyRunning,
    MissingPort,
    NotProject(PathBuf),
    Worker(std::io::Error), // 创建后台线程失败，调用方须恢复已释放的监视。
}

/// 编译烧录控制器；子进程输出只经事件总线离开 worker。
pub struct BuildController
{
    ui: Sender<UiEvent>,
    dropped_logs: Arc<AtomicU64>,
    running: Arc<AtomicBool>, // 任务受理到 UI 收到结束事件；关窗时也用它停止等待队列。
    worker: Option<JoinHandle<()>>,
}

impl ToolKind
{
    /// 返回事件 kind；用于主线程区分任务类型。
    pub fn name(self) -> &'static str
    {
        match self
        {
            Self::Build => "build",
            Self::Flash => "flash",
            Self::BuildFlash => "buildflash",
        }
    }

    /// 返回中文操作名；用于开始和结束日志。
    pub fn label(self) -> &'static str
    {
        match self
        {
            Self::Build => "编译",
            Self::Flash => "烧录",
            Self::BuildFlash => "编译+烧录",
        }
    }

    /// 判断命令是否访问串口；返回是否需要非空 port。
    pub fn needs_port(self) -> bool
    {
        !matches!(self, Self::Build)
    }
}

impl BuildRequest
{
    /// 校验 kind 对应的工程 project_root 与端口 port；返回可执行请求或预检错误，绝不访问串口。
    pub fn new(kind: ToolKind, project_root: PathBuf, port: &str) -> Result<Self, BuildError>
    {
        if !project_root.join("CMakeLists.txt").is_file() // 不是工程目录时保持现有串口和日志不变。
        {
            return Err(BuildError::NotProject(project_root));
        }
        let command = build_tool_command(kind, DEFAULT_IDF_PROFILE, port)?; // 烧录类请求必须有端口。
        Ok(Self { kind, project_root, command })
    }
}

impl Display for BuildError
{
    /// 把启动错误变成可直接显示的文本；output 为格式化目标，返回格式结果。
    fn fmt(&self, output: &mut Formatter<'_>) -> std::fmt::Result
    {
        match self
        {
            Self::AlreadyRunning => write!(output, "已有编译/烧录任务在运行"),
            Self::Worker(error) => write!(output, "创建编译/烧录线程失败: {error}"),
            Self::MissingPort => write!(output, "未选择/检测到端口，无法烧录"),
            Self::NotProject(path) => write!(output, "不是 ESP-IDF 工程目录: {}", path.display()),
        }
    }
}

impl Error for BuildError {}

/// 构造 PowerShell 命令；kind/profile/port 为请求字段，缺端口时返回 MissingPort。
pub fn build_tool_command(kind: ToolKind, profile: &str, port: &str) -> Result<String, BuildError>
{
    if kind.needs_port() && port.trim().is_empty()
    {
        return Err(BuildError::MissingPort);
    }
    let prefix = format!("[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false); $env:PYTHONIOENCODING = 'utf-8'; . '{}'; if (-not $?) {{ exit 1 }}; $LASTEXITCODE = $null; ", profile.replace('\'', "''"));
    let port = port.trim().replace('\'', "''"); // 端口作为单个参数传入，名称中的单引号按 PowerShell 字面量转义。
    // 统一加 --no-hints：idf.py 的提示引擎会在 build/log 下创建临时日志并在失败时回读，
    // 该目录被外部进程瞬时占用时编译会以 Permission denied 失败且看不到真实错误；
    // JOYTOOL 直接展示子进程原始输出，不依赖这些提示。
    let action = match kind
    {
        ToolKind::Build => "idf.py --no-hints build".to_string(),
        ToolKind::Flash => format!("idf.py --no-hints -p '{port}' flash"),
        ToolKind::BuildFlash => format!("idf.py --no-hints -p '{port}' build flash"),
    };
    Ok(prefix + &action + "; $succeeded = $?; if ($null -ne $LASTEXITCODE) { exit $LASTEXITCODE }; if (-not $succeeded) { exit 1 }")
}

/// 给 ui 上报 kind 操作的 message；finished 有值表示终态，running 清零后不再等待主窗口。
fn emit_task(ui: &Sender<UiEvent>, kind: ToolKind, message: String, finished: Option<bool>, running: &AtomicBool)
{
    let mut event = UiEvent::Task(TaskEvent
    {
        kind: kind.name().to_string(),
        message,
        progress: None,
        finished,
    });
    if finished.is_none() // 普通开始提示不承担释放工具按钮或串口重连的职责。
    {
        emit(ui, event);
        return;
    }
    while running.load(Ordering::Acquire) // 仅在后台线程等候；关窗不再需要终态通知。
    {
        match ui.send_timeout(event, std::time::Duration::from_millis(100))
        {
            Ok(()) =>
            {
                crate::events::notify();
                return;
            }
            Err(crossbeam_channel::SendTimeoutError::Timeout(pending)) => event = pending,
            Err(crossbeam_channel::SendTimeoutError::Disconnected(_)) => return,
        }
    }
}

/// 逐行转发子进程输出；reader 为合并后的 stdout，ui/dropped 为日志通道。
fn forward_output(reader: impl Read, ui: &Sender<UiEvent>, dropped: &AtomicU64)
{
    let mut reader = BufReader::new(reader);
    let mut bytes = Vec::new();
    loop
    {
        bytes.clear();
        let count = reader.read_until(b'\n', &mut bytes).unwrap_or(0);
        if count == 0
        {
            break;
        }
        while matches!(bytes.last(), Some(b'\r' | b'\n'))
        {
            bytes.pop();
        }
        let line = String::from_utf8_lossy(&bytes).into_owned();
        emit_log(ui, dropped, "MON", line, true); // 编译输出不是串口收包，当前会话开启时写入 MON 日志。
    }
}

/// 按已预检的 request 启动 PowerShell；返回子进程与合并输出读端，失败返回 I/O 错误。
fn spawn_process(request: &BuildRequest) -> std::io::Result<(std::process::Child, std::io::PipeReader)>
{
    let (output, writer) = std::io::pipe()?; // PowerShell 自身启动错误和 IDF 标准输出进入同一条管道。
    let mut process = Command::new("powershell"); // 只启动后台任务，不建立额外命令解释层。
    process.args(["-NoProfile", "-ExecutionPolicy", "Bypass", "-Command"])
        .arg(&request.command)
        .current_dir(&request.project_root)
        .stdout(Stdio::from(writer.try_clone()?))
        .stderr(Stdio::from(writer))
        .stdin(Stdio::null());
    hide_window(&mut process);
    Ok((process.spawn()?, output))
}

/// Windows 下隐藏控制台；process 为待启动命令，非 Windows 不修改命令。
#[cfg(windows)]
fn hide_window(process: &mut Command)
{
    use std::os::windows::process::CommandExt;
    process.creation_flags(CREATE_NO_WINDOW);
}

/// 非 Windows 不设置创建标志；process 为待启动命令。
#[cfg(not(windows))]
fn hide_window(_process: &mut Command) {}

/// 消费 child 的 output；request 决定任务名，ui/dropped 接收日志，running 控制关窗后是否仍需上报。
fn finish_process(
    mut child: std::process::Child,
    output: std::io::PipeReader, // stdout/stderr 共用的读端，子进程关闭后返回 EOF。
    request: &BuildRequest,
    ui: &Sender<UiEvent>,
    dropped: &AtomicU64,
    running: &AtomicBool,
)
{
    forward_output(output, ui, dropped);
    let status = child.wait();
    let ok = status.as_ref().is_ok_and(|value| value.success());
    let code = status.ok().and_then(|value| value.code()).unwrap_or(-1);
    let result = if ok { "成功" } else { "失败" };
    let message = format!("=== {}{result} (退出码 {code}) ===", request.kind.label());
    emit_task(ui, request.kind, message, Some(ok), running);
}

/// 一次性任务目录；request 为完整参数，ui/dropped/running 为共享上报状态。
fn tool_worker(request: BuildRequest, ui: Sender<UiEvent>, dropped: Arc<AtomicU64>, running: Arc<AtomicBool>)
{
    let start = format!(
        "=== 开始{}  (cwd={}) ===",
        request.kind.label(),
        request.project_root.display()
    );
    emit_task(&ui, request.kind, start, None, &running);
    match spawn_process(&request)
    {
        Ok((child, output)) => finish_process(child, output, &request, &ui, &dropped, &running),
        Err(error) =>
        {
            let message = format!("!! {} 启动失败: {error}", request.kind.label());
            emit_task(&ui, request.kind, message, Some(false), &running);
        }
    }
    // 由主窗口消费结束通知时解除互斥，避免其他页面在旧任务恢复串口前启动。
}

impl BuildController
{
    /// 建立控制器；ui/dropped_logs 来自统一事件总线，初始没有子进程。
    pub fn new(ui: Sender<UiEvent>, dropped_logs: Arc<AtomicU64>) -> Self
    {
        Self {
            ui,
            dropped_logs,
            running: Arc::new(AtomicBool::new(false)),
            worker: None,
        }
    }

    /// 返回工具是否仍被占用，包含子进程已退出但 UI 尚未处理终态的短暂阶段。
    pub fn is_running(&self) -> bool
    {
        self.running.load(Ordering::Acquire)
    }

    /// 后台执行已预检的 request；重复启动或创建线程失败时返回错误。
    pub fn start(&mut self, request: BuildRequest) -> Result<(), BuildError>
    {
        if self.is_running()
        {
            return Err(BuildError::AlreadyRunning);
        }
        self.running.store(true, Ordering::Release);
        let ui = self.ui.clone();
        let dropped = self.dropped_logs.clone();
        let running = self.running.clone();
        match thread::Builder::new().name("joytool-idf".into()).spawn(move || tool_worker(request, ui, dropped, running))
        {
            Ok(worker) =>
            {
                self.worker = Some(worker);
                Ok(())
            }
            Err(error) =>
            {
                self.running.store(false, Ordering::Release);
                Err(BuildError::Worker(error))
            }
        }
    }

    /// 消费任务结束通知或关窗时释放互斥并回收后台线程；关窗无需再等 UI 消费队列。
    pub fn shutdown(&mut self)
    {
        self.running.store(false, Ordering::Release);
        if let Some(worker) = self.worker.take() // 未启动或已经回收时无需等待。
        {
            let _ = worker.join();
        }
    }
}

impl Drop for BuildController
{
    /// 销毁前等待 worker，避免线程继续使用已释放的事件端。
    fn drop(&mut self)
    {
        self.shutdown();
    }
}

#[cfg(test)]
mod tests
{
    use super::*;

    /// 用内存中的输出代替子进程；无参数，核对每行都是需要写入会话的工具提示。
    #[test]
    fn process_output_requests_monitor_recording_not_serial_send()
    {
        let (sender, receiver) = crossbeam_channel::bounded(2); // 不创建子进程。
        let dropped = AtomicU64::new(0); // 两行应全部送达。
        forward_output(&b"stdout-marker\r\nstderr-marker\n"[..], &sender, &dropped);
        for expected in ["stdout-marker", "stderr-marker"]
        {
            assert!(matches!(receiver.recv().unwrap(), UiEvent::Serial(crate::events::SerialEvent::Log { level: "MON", text, record: true }) if text == expected));
        }
        assert_eq!(dropped.load(Ordering::Relaxed), 0);
    }

    #[test]
    fn constructs_all_reference_idf_commands()
    {
        for (kind, port, action) in [
            (ToolKind::Build,      "",      "idf.py --no-hints build"),
            (ToolKind::Flash,      "COM44", "idf.py --no-hints -p 'COM44' flash"),
            (ToolKind::BuildFlash, "COM44", "idf.py --no-hints -p 'COM44' build flash"),
        ]
        {
            let script = build_tool_command(kind, DEFAULT_IDF_PROFILE, port).unwrap(); // 仅生成命令字符串，不运行 IDF。
            assert!(script.contains(&format!(". '{DEFAULT_IDF_PROFILE}';")));
            assert!(script.contains(&format!("; {action};")));
            assert!(script.contains("exit $LASTEXITCODE"));
        }
    }

    #[test]
    fn flash_requires_port_but_build_does_not()
    {
        assert!(matches!(
            build_tool_command(ToolKind::Flash, DEFAULT_IDF_PROFILE, " "),
            Err(BuildError::MissingPort)
        ));
        assert!(build_tool_command(ToolKind::Build, DEFAULT_IDF_PROFILE, "").is_ok());
    }
    /// 无效输入不进入设备交接；合法临时工程使用已预检的参数，不依赖真实 profile 或设备。
    #[test]
    fn preflight_rejects_invalid_project_and_missing_flash_port()
    {
        let directory = tempfile::tempdir().unwrap(); // 只在指定测试临时目录创建伪工程标记。
        let root = directory.path().to_path_buf(); // 每个断言都检查同一目录状态。
        assert!(matches!(BuildRequest::new(ToolKind::Flash, root.clone(), "COM1"), Err(BuildError::NotProject(_))));
        std::fs::File::create(root.join("CMakeLists.txt")).unwrap();
        assert!(matches!(BuildRequest::new(ToolKind::BuildFlash, root.clone(), " "), Err(BuildError::MissingPort)));
        assert!(BuildRequest::new(ToolKind::Build, root, "").is_ok());
        let command = build_tool_command(ToolKind::Flash, r"C:\含 空格的目录\profile's.ps1", "port's name").unwrap();
        assert!(command.contains("profile''s.ps1';"));
        assert!(command.contains("-p 'port''s name'"));
    }

    /// 占满 UI 队列超过原 100ms 超时，再腾出一个位置，完成事件仍必须送达一次。
    #[test]
    fn completion_survives_a_temporarily_full_queue()
    {
        let (tx, rx) = crossbeam_channel::bounded(1); // 一项即可模拟真实队列被高频日志占满。
        let running = AtomicBool::new(true); // 本测试不关窗，必须等待 UI 接收。
        emit_task(&tx, ToolKind::BuildFlash, "start".into(), None, &running);
        std::thread::scope(|scope|
        {
            let (entered, ready) = crossbeam_channel::bounded(0); // 确认后台线程开始后再制造阻塞窗口。
            let waiting = &running;
            let handle = scope.spawn(move ||
            {
                entered.send(()).unwrap();
                emit_task(&tx, ToolKind::BuildFlash, "end".into(), Some(false), waiting);
            });
            ready.recv().unwrap();
            std::thread::sleep(std::time::Duration::from_millis(210));
            assert!(matches!(rx.try_recv().unwrap(), UiEvent::Task(TaskEvent { finished: None, .. })));
            assert!(matches!(rx.recv_timeout(std::time::Duration::from_secs(2)).unwrap(), UiEvent::Task(TaskEvent { finished: Some(false), .. })));
            handle.join().unwrap();
            assert!(rx.is_empty());
        });
    }

}
