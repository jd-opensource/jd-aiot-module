/* ========================== US673 OTA worker 框架卡 ==========================
 * 职责：一次性执行桥接、START、DATA、FINISH，并统一退出桥接和上报结果。
 *
 *   来源（入口 2）              关键链路（本模块）                    去向（出口 2）
 * ① OtaJob ─► run_ota ─► enter/start/data/finish ─► OtaTransport::send
 * ② CIAS Receiver ─► wait_response ─[未取消]─► 响应分派 ─► UiEvent::Task
 *
 * [前置条件] START 三次；DATA 每包总发送最多 100 次；FINISH 只发送一次
 * 时序：0F0B → write_all 回执 → 切 CIAS → START → DATA/ACK → FINISH/0503 → magic → 文本
 * 取消：各阶段检查；退出后的 3s 等待不取消，始终尝试 magic 并恢复文本模式
 * ==================================================================== */

use crate::events::{emit, TaskEvent, UiEvent};
use crate::ota::controller::Us673OtaError;
use crate::ota::protocol::{
    data_frame, enter_bridge_frame, finish_frame, sequence_after_ack, start_frame, MAX_FIRMWARE_SIZE,
    PT_EXIT_MAGIC,
};
use crate::ota::transport::{OtaSendCompletion, OtaTransport};
use crate::serial::CiasFrame;
use crossbeam_channel::Sender;
use jproto::cias::{
    CMD_OTA_DATA_OK, CMD_OTA_FAIL, CMD_OTA_START, CMD_OTA_SUCCESS, OTA_DATA_CHUNK_SIZE,
};
use std::fs;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;
use std::thread;
use std::time::{Duration, Instant};

const TASK_KIND: &str = "us673";
const START_ATTEMPTS: usize = 3;
pub(crate) const DATA_ATTEMPTS: usize = 100;
const BRIDGE_DELAY: Duration = Duration::from_millis(300);
const EXIT_DELAY: Duration = Duration::from_secs(3);
const RESPONSE_TIMEOUT: Duration = Duration::from_secs(5);
const FINISH_TIMEOUT: Duration = Duration::from_secs(120);
const POLL_INTERVAL: Duration = Duration::from_millis(100);

/// 一轮任务的超时配置；测试只缩短等待，不改变状态机与帧内容。
#[derive(Clone, Copy)]
pub(crate) struct OtaTiming
{
    bridge_delay: Duration,
    exit_delay: Duration,
    response_timeout: Duration,
    finish_timeout: Duration,
    poll_interval: Duration,
}

/// 一轮升级的全部输入；只有 worker 线程读取固件和修改协议进度。
pub(crate) struct OtaJob
{
    pub(crate) transport: Arc<dyn OtaTransport>,
    pub(crate) path: PathBuf,
    pub(crate) firmware: Vec<u8>,
    pub(crate) cancel: Arc<AtomicBool>,
    pub(crate) ui: Sender<UiEvent>,
    pub(crate) timing: OtaTiming,
}

impl Default for OtaTiming
{
    /// 返回 Python 参照使用的 0.3s、5s、120s、3s 与 0.1s 配置。
    fn default() -> Self
    {
        Self {
            bridge_delay: BRIDGE_DELAY,
            exit_delay: EXIT_DELAY,
            response_timeout: RESPONSE_TIMEOUT,
            finish_timeout: FINISH_TIMEOUT,
            poll_interval: POLL_INTERVAL,
        }
    }
}

impl OtaTiming
{
    /// 返回无真实硬件的短等待配置；协议次数与顺序保持生产值。
    #[cfg(test)]
    pub(crate) fn test() -> Self
    {
        Self {
            bridge_delay: Duration::ZERO,
            exit_delay: Duration::ZERO,
            response_timeout: Duration::from_millis(5),
            finish_timeout: Duration::from_millis(100),
            poll_interval: Duration::from_millis(1),
        }
    }
}

/// 发送 Task 事件；message/progress/finished 分别表示状态、百分比和结束结果。
fn emit_task(ui: &Sender<UiEvent>, message: String, progress: Option<u32>, finished: Option<bool>)
{
    let event = TaskEvent { kind: TASK_KIND.to_string(), message, progress, finished };
    emit(ui, UiEvent::Task(event));
}

/// 上报阶段文字；job 携带统一 UI 通道，无进度和结束含义。
fn emit_status(job: &OtaJob, message: String)
{
    emit_task(&job.ui, message, None, None);
}

/// 检查取消标志；cancel 为本次任务唯一取消来源，已请求时返回 Cancelled。
fn ensure_not_cancelled(cancel: &AtomicBool) -> Result<(), Us673OtaError>
{
    if cancel.load(Ordering::Acquire)
    {
        return Err(Us673OtaError::Cancelled);
    }
    Ok(())
}

/// 可取消地等待一段时序；job 提供取消与轮询间隔，duration 为总等待上限。
fn cancelable_sleep(job: &OtaJob, duration: Duration) -> Result<(), Us673OtaError>
{
    let deadline = Instant::now() + duration;
    loop
    {
        ensure_not_cancelled(&job.cancel)?;
        let remaining = deadline.saturating_duration_since(Instant::now());
        if remaining.is_zero()
        {
            return Ok(());
        }
        thread::sleep(remaining.min(job.timing.poll_interval));
    }
}

/// 等待第一条 CIAS 响应；timeout 为阶段总上限，取消与订阅错误立即返回。
fn wait_response(job: &OtaJob, timeout: Duration) -> Result<Option<CiasFrame>, Us673OtaError>
{
    let deadline = Instant::now() + timeout;
    loop
    {
        ensure_not_cancelled(&job.cancel)?;
        let remaining = deadline.saturating_duration_since(Instant::now());
        if remaining.is_zero()
        {
            return Ok(None);
        }
        let slice = remaining.min(job.timing.poll_interval);
        if let Some(frame) = job.transport.receive(slice).map_err(Us673OtaError::Transport)?
        {
            return Ok(Some(frame));
        }
    }
}

/// 等待真实 write_all；completion 来自一次已入队发送，timeout 为阶段总上限。
fn wait_write(
    job: &OtaJob,
    completion: &OtaSendCompletion,
    timeout: Duration,
) -> Result<(), Us673OtaError>
{
    let deadline = Instant::now() + timeout;
    loop
    {
        ensure_not_cancelled(&job.cancel)?;
        let remaining = deadline.saturating_duration_since(Instant::now());
        if remaining.is_zero()
        {
            return Err(Us673OtaError::Transport("等待串口写线结果超时".to_string()));
        }
        let slice = remaining.min(job.timing.poll_interval);
        if completion.receive(slice).map_err(Us673OtaError::Transport)?.is_some()
        {
            return Ok(());
        }
    }
}

/// 将 CIAS 入队；Ok 只表示入队，本次尝试结果仍由设备响应决定。
fn send_cias(job: &OtaJob, frame: Vec<u8>) -> Result<(), Us673OtaError>
{
    job.transport.send(frame).map_err(Us673OtaError::Transport)?;
    Ok(())
}

/// 进入裸透传；job 提供串口边界，bridge_entered 记录是否必须发送退出魔术字。
fn enter_bridge(job: &OtaJob, bridge_entered: &mut bool) -> Result<(), Us673OtaError>
{
    ensure_not_cancelled(&job.cancel)?;
    emit_task(&job.ui, "进入 US673 透传桥接…".to_string(), Some(0), None);
    job.transport.clear_responses();
    let completion = job.transport.send(enter_bridge_frame()).map_err(Us673OtaError::EnterBridge)?;
    wait_write(job, &completion, job.timing.response_timeout).map_err(|error| match error
    {
        Us673OtaError::Transport(message) => Us673OtaError::EnterBridge(message),
        other => other,
    })?;
    job.transport.set_passthrough(true).map_err(Us673OtaError::EnterBridge)?;
    *bridge_entered = true;
    cancelable_sleep(job, job.timing.bridge_delay)
}

/// 完成三次以内的 START 握手；0501 确认成功，050F 与其他响应进入下一次尝试。
fn start_handshake(job: &OtaJob) -> Result<(), Us673OtaError>
{
    let size = job.firmware.len() as u32;
    let frame = start_frame(size);
    emit_status(job, format!("OTA_START size={size}"));
    for _ in 0..START_ATTEMPTS
    {
        ensure_not_cancelled(&job.cancel)?;
        match send_cias(job, frame.clone())
        {
            Ok(()) => {}
            Err(error @ Us673OtaError::Cancelled) => return Err(error),
            Err(_) => continue,
        }
        let Some(response) = wait_response(job, job.timing.response_timeout)? else
        {
            continue;
        };
        if response.cmd == CMD_OTA_START
        {
            emit_status(job, "US673 确认 OTA_START, 传输中…".to_string());
            return Ok(());
        }
        // 050F 与其他非 START 响应只结束本次尝试，不直接终止握手。
    }
    Err(Us673OtaError::StartTimeout)
}

/// 解释 DATA 响应；response/current 为回包和当前序号，Ok(None) 表示需要重发。
fn data_response_next(
    response: &CiasFrame,
    current: usize,
) -> Result<Option<usize>, Us673OtaError>
{
    if response.cmd == CMD_OTA_FAIL
    {
        return Err(Us673OtaError::DeviceFail);
    }
    if response.cmd == CMD_OTA_DATA_OK
    {
        return Ok(Some(sequence_after_ack(response, current)));
    }
    Ok(None)
}

/// 发送并确认一个固件片段；job/sequence 定位数据，返回 ACK 校准后的下一序号。
fn transfer_packet(job: &OtaJob, sequence: usize) -> Result<usize, Us673OtaError>
{
    let offset = sequence * OTA_DATA_CHUNK_SIZE;
    let end = (offset + OTA_DATA_CHUNK_SIZE).min(job.firmware.len());
    let frame = data_frame(sequence as u32, &job.firmware[offset..end])
        .map_err(|error| Us673OtaError::Protocol(error.to_string()))?;
    for _ in 0..DATA_ATTEMPTS
    {
        ensure_not_cancelled(&job.cancel)?;
        match send_cias(job, frame.clone())
        {
            Ok(()) => {}
            Err(error @ Us673OtaError::Cancelled) => return Err(error),
            Err(_) => continue,
        }
        let Some(response) = wait_response(job, job.timing.response_timeout)? else
        {
            continue;
        };
        if let Some(next) = data_response_next(&response, sequence)?
        {
            return Ok(next);
        }
    }
    Err(Us673OtaError::RetryExhausted { sequence })
}

/// 上报已确认进度；sequence 为下一包序号，按设备 ACK 校准后计算字节数。
fn emit_progress(job: &OtaJob, sequence: usize)
{
    let sent = sequence.saturating_mul(OTA_DATA_CHUNK_SIZE).min(job.firmware.len());
    let percent = (sent * 100 / job.firmware.len()) as u32;
    let message = format!("已确认 {sent}/{} 字节", job.firmware.len());
    emit_task(&job.ui, message, Some(percent), None);
}

/// 逐包发送整个固件；job 含完整字节，设备 FAIL 或单包百次失败立即返回。
fn transfer_data(job: &OtaJob) -> Result<(), Us673OtaError>
{
    let total = (job.firmware.len() - 1) / OTA_DATA_CHUNK_SIZE + 1;
    let mut sequence = 0_usize;
    while sequence < total
    {
        ensure_not_cancelled(&job.cancel)?;
        sequence = transfer_packet(job, sequence)?;
        emit_progress(job, sequence);
    }
    Ok(())
}

/// 判断 FINISH 响应；response 为第一条回包，只有 0503 表示成功。
fn finish_response(response: Option<CiasFrame>) -> Result<(), Us673OtaError>
{
    match response
    {
        Some(frame) if frame.cmd == CMD_OTA_SUCCESS => Ok(()),
        Some(frame) => Err(Us673OtaError::FinishFailed(format!("0x{:04X}", frame.cmd))),
        None => Err(Us673OtaError::FinishFailed("None".to_string())),
    }
}

/// 发送一次 FINISH 并等待最终校验；job 提供 120 秒生产超时。
fn finish_transfer(job: &OtaJob) -> Result<(), Us673OtaError>
{
    emit_status(job, "发送 DATA_FINISH, 等待 US673 校验…".to_string());
    let result = send_cias(job, finish_frame())
        .and_then(|()| wait_response(job, job.timing.finish_timeout));
    match result
    {
        Ok(response) => finish_response(response),
        Err(Us673OtaError::Cancelled) => finish_response(None),
        Err(error) => Err(error),
    }
}

/// 一次性读取固件并检查本地边界；path 为用户选择的真实文件。
fn read_firmware(path: &Path) -> Result<Vec<u8>, Us673OtaError>
{
    let firmware = fs::read(path)
        .map_err(|error| Us673OtaError::ReadFile(format!("{}: {error}", path.display())))?;
    if firmware.is_empty()
    {
        return Err(Us673OtaError::EmptyFirmware);
    }
    if firmware.len() > MAX_FIRMWARE_SIZE
    {
        return Err(Us673OtaError::FirmwareTooLarge {
            actual: firmware.len(),
            maximum: MAX_FIRMWARE_SIZE,
        });
    }
    Ok(firmware)
}

/// 一次性作业目录；job 为完整输入，任一步失败都交给统一结束函数。
fn run_transfer(job: &OtaJob, bridge_entered: &mut bool) -> Result<(), Us673OtaError>
{
    enter_bridge(job, bridge_entered)?;
    start_handshake(job)?;
    transfer_data(job)?;
    finish_transfer(job)
}

/// 统一结束一轮升级；result 决定最终事件，未进入桥接时不发魔术字也不等待。
fn finish_ota(job: &OtaJob, result: Result<(), Us673OtaError>, bridge_entered: bool)
{
    let success = result.is_ok();
    let message = match result
    {
        Ok(()) => "US673 升级成功! 设备将重启".to_string(),
        Err(error) => error.to_string(),
    };
    // 进入过 CIAS 或本地文件检查失败都按统一收尾尝试退出魔术字。
    if bridge_entered
    {
        let _ = job.transport.send(PT_EXIT_MAGIC.to_vec());
        thread::sleep(job.timing.exit_delay);
    }
    let _ = job.transport.set_passthrough(false);
    let progress = if success { Some(100) } else { None };
    emit_task(&job.ui, message, progress, Some(success));
}

/// worker 入口；job/running 为任务资源和共享运行标志，结束后只由本线程清标志。
pub(crate) fn run_ota(mut job: OtaJob, running: Arc<AtomicBool>)
{
    let mut bridge_entered = false;
    let result = read_firmware(&job.path).and_then(|firmware|
    {
        job.firmware = firmware;
        run_transfer(&job, &mut bridge_entered)
    });
    let force_exit = matches!(
        &result,
        Err(Us673OtaError::ReadFile(_)
            | Us673OtaError::EmptyFirmware
            | Us673OtaError::FirmwareTooLarge { .. })
    );
    finish_ota(&job, result, bridge_entered || force_exit);
    running.store(false, Ordering::Release);
}

#[cfg(test)]
mod tests
{
    use super::*;
    use crate::events::EventBus;
    use crate::ota::controller::Us673OtaController;
    use crate::ota::protocol::PT_EXIT_MAGIC;
    use crate::ota::transport::mock::{response, MockTransport};
    use jproto::cias::{decode_cias_frame, CMD_OTA_CHECKSUM_ERROR, CMD_OTA_DATA, CMD_OTA_DATA_FINISH};
    use std::path::PathBuf;

    struct Fixture
    {
        controller: Us673OtaController,
        transport: Arc<MockTransport>,
        bus: EventBus,
        path: PathBuf,
    }

    fn start_fixture(name: &str, firmware: Vec<u8>, scripts: Vec<Vec<CiasFrame>>) -> Fixture
    {
        start_configured_fixture(name, firmware, scripts, |_| {})
    }

    fn start_configured_fixture(
        name: &str,
        firmware: Vec<u8>,
        scripts: Vec<Vec<CiasFrame>>,
        configure: impl FnOnce(&MockTransport),
    ) -> Fixture
    {
        let transport = MockTransport::new();
        transport.set_scripts(scripts);
        configure(&transport);
        let bus = EventBus::new();
        let timing = OtaTiming::test();
        let mut controller = Us673OtaController::from_test_transport(
            bus.sender(), transport.clone(), timing,
        );
        let path = std::env::current_dir().unwrap().join("target")
            .join(format!("joytool-ota-worker-{}-{name}", std::process::id()));
        std::fs::write(&path, firmware)
            .unwrap_or_else(|error| panic!("写入测试固件 {} 失败: {error}", path.display()));
        controller.start(&path).unwrap();
        Fixture { controller, transport, bus, path }
    }

    fn wait_for_command(transport: &MockTransport, cmd: u16)
    {
        let deadline = Instant::now() + Duration::from_secs(2);
        while transport.command_count(cmd) == 0 && Instant::now() < deadline
        {
            thread::sleep(Duration::from_millis(1));
        }
        assert!(transport.command_count(cmd) > 0, "未等到 CIAS 命令 0x{cmd:04X}");
    }

    fn finish_fixture_tasks(fixture: &mut Fixture) -> Vec<TaskEvent>
    {
        let deadline = Instant::now() + Duration::from_secs(3);
        while fixture.controller.is_running() && Instant::now() < deadline
        {
            thread::sleep(Duration::from_millis(1));
        }
        assert!(!fixture.controller.is_running());
        fixture.controller.shutdown();
        let _ = std::fs::remove_file(&fixture.path);
        fixture.bus.receiver().try_iter().filter_map(|event| match event
        {
            UiEvent::Task(task) => Some(task),
            _ => None,
        }).collect()
    }

    fn finish_fixture(fixture: &mut Fixture) -> TaskEvent
    {
        finish_fixture_tasks(fixture).into_iter()
            .find(|task| task.finished.is_some())
            .expect("缺少 us673 最终事件")
    }

    fn cias_sends(transport: &MockTransport, cmd: u16) -> Vec<Vec<u8>>
    {
        transport.sent()
            .into_iter()
            .filter(|bytes| decode_cias_frame(bytes).is_ok_and(|frame| frame.cmd == cmd))
            .collect()
    }

    fn data_sequences(transport: &MockTransport) -> Vec<u32>
    {
        cias_sends(transport, CMD_OTA_DATA)
            .iter()
            .map(|bytes| u32::from_le_bytes(bytes[16..20].try_into().unwrap()))
            .collect()
    }

    fn assert_bridge_restored(fixture: &Fixture)
    {
        assert_eq!(fixture.transport.modes(), [true, false]);
        assert_eq!(fixture.transport.sent().last().unwrap(), &PT_EXIT_MAGIC.to_vec());
    }

    #[test]
    fn checksum_error_resends_identical_packet()
    {
        let scripts = vec![
            vec![response(CMD_OTA_START, vec![])],
            vec![response(CMD_OTA_CHECKSUM_ERROR, vec![])],
            vec![response(CMD_OTA_DATA_OK, 0_u32.to_le_bytes().to_vec())],
            vec![response(CMD_OTA_SUCCESS, vec![])],
        ];
        let mut fixture = start_fixture("checksum.bin", vec![0x5A; 10], scripts);
        let tasks = finish_fixture_tasks(&mut fixture);
        let final_event = tasks.iter().find(|task| task.finished.is_some()).unwrap();
        let packets = cias_sends(&fixture.transport, CMD_OTA_DATA);
        assert_eq!(final_event.finished, Some(true));
        assert_eq!(final_event.kind, "us673");
        assert_eq!(final_event.progress, Some(100));
        assert_eq!(tasks.len(), 6, "重试不得增加状态 Task");
        assert_eq!(tasks.iter().filter(|task| task.progress.is_some()).count(), 3);
        assert_eq!(packets.len(), 2);
        assert_eq!(packets[0], packets[1]);
    }

    #[test]
    fn ack_sequence_realigns_next_packet()
    {
        let scripts = vec![
            vec![response(CMD_OTA_START, vec![])],
            vec![response(CMD_OTA_DATA_OK, 1_u32.to_le_bytes().to_vec())],
            vec![response(CMD_OTA_DATA_OK, 2_u32.to_le_bytes().to_vec())],
            vec![response(CMD_OTA_SUCCESS, vec![])],
        ];
        let mut fixture = start_fixture("sequence.bin", vec![0x33; 2041], scripts);
        assert_eq!(finish_fixture(&mut fixture).finished, Some(true));
        assert_eq!(data_sequences(&fixture.transport), [0, 2]);
    }

    #[test]
    fn one_packet_has_at_most_100_total_sends()
    {
        let scripts = vec![vec![response(CMD_OTA_START, vec![])]];
        let mut fixture = start_fixture("retry.bin", vec![1], scripts);
        let final_event = finish_fixture(&mut fixture);
        assert_eq!(fixture.transport.command_count(CMD_OTA_DATA), DATA_ATTEMPTS);
        assert_eq!(final_event.finished, Some(false));
        assert!(final_event.message.contains("重试 100 次失败"));
    }

    #[test]
    fn device_fail_skips_retry_and_finish()
    {
        let scripts = vec![
            vec![response(CMD_OTA_START, vec![])],
            vec![response(CMD_OTA_FAIL, vec![])],
        ];
        let mut fixture = start_fixture("fail.bin", vec![1], scripts);
        assert_eq!(finish_fixture(&mut fixture).message, "US673 报告 FAIL");
        assert_eq!(fixture.transport.command_count(CMD_OTA_DATA), 1);
        assert_eq!(fixture.transport.command_count(CMD_OTA_DATA_FINISH), 0);
    }

    #[test]
    fn start_timeout_uses_three_attempts()
    {
        let mut fixture = start_fixture("start-timeout.bin", vec![1], vec![]);
        assert_eq!(finish_fixture(&mut fixture).message, Us673OtaError::StartTimeout.to_string());
        assert_eq!(fixture.transport.command_count(CMD_OTA_START), START_ATTEMPTS);
        assert_eq!(fixture.transport.command_count(CMD_OTA_DATA), 0);
    }

    #[test]
    fn start_fail_response_uses_next_attempt()
    {
        let scripts = vec![
            vec![response(CMD_OTA_FAIL, vec![])],
            vec![response(CMD_OTA_START, vec![])],
            vec![response(CMD_OTA_DATA_OK, 0_u32.to_le_bytes().to_vec())],
            vec![response(CMD_OTA_SUCCESS, vec![])],
        ];
        let mut fixture = start_fixture("start-fail.bin", vec![1], scripts);
        assert_eq!(finish_fixture(&mut fixture).finished, Some(true));
        assert_eq!(fixture.transport.command_count(CMD_OTA_START), 2);
        assert_eq!(fixture.transport.command_count(CMD_OTA_DATA), 1);
    }

    #[test]
    fn cancel_during_data_still_exits_bridge()
    {
        let scripts = vec![vec![response(CMD_OTA_START, vec![])]];
        let mut fixture = start_fixture("cancel-data.bin", vec![1], scripts);
        wait_for_command(&fixture.transport, CMD_OTA_DATA);
        fixture.controller.cancel();
        let final_event = finish_fixture(&mut fixture);
        assert_eq!(final_event.message, "已取消");
        assert_bridge_restored(&fixture);
    }

    #[test]
    fn cancel_during_finish_uses_finish_failure()
    {
        let scripts = vec![
            vec![response(CMD_OTA_START, vec![])],
            vec![response(CMD_OTA_DATA_OK, 0_u32.to_le_bytes().to_vec())],
            vec![],
        ];
        let mut fixture = start_fixture("cancel-finish.bin", vec![1], scripts);
        wait_for_command(&fixture.transport, CMD_OTA_DATA_FINISH);
        fixture.controller.cancel();
        let final_event = finish_fixture(&mut fixture);
        assert_eq!(final_event.finished, Some(false));
        assert_eq!(final_event.message, "升级失败/超时 (resp=None)");
        assert_bridge_restored(&fixture);
    }

    #[test]
    fn finish_fail_response_uses_unified_failure_text()
    {
        let scripts = vec![
            vec![response(CMD_OTA_START, vec![])],
            vec![response(CMD_OTA_DATA_OK, 0_u32.to_le_bytes().to_vec())],
            vec![response(CMD_OTA_FAIL, vec![])],
        ];
        let mut fixture = start_fixture("finish-fail.bin", vec![1], scripts);
        let final_event = finish_fixture(&mut fixture);
        assert_eq!(final_event.finished, Some(false));
        assert_eq!(final_event.message, "升级失败/超时 (resp=0x050F)");
        assert_bridge_restored(&fixture);
    }

    #[test]
    fn enter_bridge_observes_write_all_failure_after_enqueue()
    {
        let mut fixture = start_configured_fixture(
            "enter-write-fail.bin",
            vec![1],
            vec![],
            |transport| transport.fail_next_write("mock write_all failed"),
        );
        let final_event = finish_fixture(&mut fixture);
        assert_eq!(final_event.finished, Some(false));
        assert_eq!(final_event.message, "进入桥接失败: mock write_all failed");
        assert_eq!(fixture.transport.command_count(CMD_OTA_START), 0);
        assert_eq!(fixture.transport.sent().len(), 1, "未进入桥接不得发送退出魔术字");
        assert_eq!(fixture.transport.modes(), [false]);
    }

    #[test]
    fn finish_timeout_sends_finish_once_and_restores_text()
    {
        let scripts = vec![
            vec![response(CMD_OTA_START, vec![])],
            vec![response(CMD_OTA_DATA_OK, 0_u32.to_le_bytes().to_vec())],
        ];
        let mut fixture = start_fixture("finish-timeout.bin", vec![1], scripts);
        assert_eq!(finish_fixture(&mut fixture).finished, Some(false));
        assert_eq!(fixture.transport.command_count(CMD_OTA_DATA_FINISH), 1);
        assert_bridge_restored(&fixture);
    }
}
