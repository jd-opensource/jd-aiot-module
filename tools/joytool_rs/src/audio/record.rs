/* ========================== 录音与 PCM 框架卡 ==========================
 * 职责：独立消费裸 PCM，写双声道 WAV，累计 jaudio 指标并管理文件关闭。
 *
 *   来源（入口 4）             关键链路（本模块）                    去向（出口 3）
 * ① WS 二进制 ─► enqueue_pcm ─[队列未满]─► 512 包队列 ─► pcm_task
 * ② pcm_task ─► decode_ws_pcm ─► WavRecorder/RecordStats ─► metrics 事件
 * ③ start ─► open_wav ─► set_recording ─► start_pcm ─► 新消费线程
 * ④ stop/断线 ─► stop_pcm ─► close_wav ─► file_closed/完整性事件
 *
 * [前置条件] WS 线程不写 WAV、不算 RMS；关闭文件前先停 PCM 消费线程
 * 时序：裸四声道 → CH0/CH1 → 写 WAV → 统计 → 250ms 节流指标
 * ==================================================================== */

use crate::audio::shared::{
    Shared, emit_audio, emit_error, is_recording, join_bounded, lock, try_emit_metrics,
};
use crate::audio::{AudioError, AudioResult};
use chrono::Local;
use crossbeam_channel::{RecvTimeoutError, TrySendError};
use jaudio::{RecordStats, WavRecorder, decode_ws_pcm};
use serde_json::json;
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, Ordering};
use std::thread::{self, JoinHandle};
use std::time::{Duration, Instant};

const PCM_RECV_MS: u64 = 100;
const PCM_JOIN_MS: u64 = 5_000;
const METRICS_INTERVAL_MS: u128 = 250;
const MODE_REF: &str = "mic_raw_aec_ref";
const MODE_OUT: &str = "mic_raw_aec_out";

#[derive(Default)]
pub(crate) struct MetricsClock
{
    pub started_at: Option<Instant>,
    pub last_emit: Option<Instant>,
}

pub(crate) struct WavSlot
{
    pub recorder: WavRecorder,
    pub path: PathBuf,
}

pub(crate) struct PcmWorker
{
    stop: Arc<AtomicBool>,
    join: JoinHandle<()>,
}

/// 把一包裸 PCM 非阻塞放入队列；shared/packet 为队列和设备二进制帧。
pub(crate) fn enqueue_pcm(shared: &Shared, packet: Vec<u8>)
{
    if let Err(TrySendError::Full(_)) = shared.pcm.sender.try_send(packet)
    {
        lock(&shared.record.stats).record_incomplete_packet();
    }
}

/// 启动唯一 PCM 消费线程；shared 为队列和 WAV 状态，旧线程未退出时拒绝新建。
pub(crate) fn start_pcm(shared: &Arc<Shared>) -> AudioResult
{
    if !stop_pcm(shared, false)
    {
        return Err(AudioError::Message("PCM 消费线程未退出，请稍后重试".into()));
    }
    let stop = Arc::new(AtomicBool::new(false));
    let worker_shared = shared.clone();
    let worker_stop = stop.clone();
    let join = thread::Builder::new()
        .name("joytool-audio-pcm".into())
        .spawn(move || pcm_task(worker_shared, worker_stop))
        .map_err(|error| AudioError::Message(format!("创建 PCM 消费线程失败: {error}")))?;
    *lock(&shared.pcm.worker) = Some(PcmWorker
    {
        stop,
        join,
    });
    Ok(())
}

/// 停止 PCM 消费线程；shared/flush 为状态和是否排空，返回线程是否已结束。
pub(crate) fn stop_pcm(shared: &Shared, flush: bool) -> bool
{
    let worker = lock(&shared.pcm.worker).take();
    let Some(worker) = worker
    else
    {
        clear_pcm(shared);
        return true;
    };
    if !flush
    {
        clear_pcm(shared);
    }
    worker.stop.store(true, Ordering::Release);
    let PcmWorker
    {
        stop,
        join,
    } = worker;
    match join_bounded(join, Duration::from_millis(PCM_JOIN_MS))
    {
        Ok(()) =>
        {
            clear_pcm(shared);
            true
        }
        Err(join) =>
        {
            *lock(&shared.pcm.worker) = Some(PcmWorker
            {
                stop,
                join,
            });
            false
        }
    }
}

/// 清空未消费 PCM；shared 为队列状态，返回时不保留旧录音帧。
fn clear_pcm(shared: &Shared)
{
    while shared.pcm.receiver.try_recv().is_ok()
    {}
}

/// 消费队列直到收到停止且队列已空；shared/stop 为状态和停止信号。
fn pcm_task(shared: Arc<Shared>, stop: Arc<AtomicBool>)
{
    loop
    {
        if stop.load(Ordering::Acquire) && shared.pcm.receiver.is_empty()
        {
            break;
        }
        match shared
            .pcm
            .receiver
            .recv_timeout(Duration::from_millis(PCM_RECV_MS))
        {
            Ok(packet) => consume_pcm(&shared, &packet),
            Err(RecvTimeoutError::Timeout) =>
            {}
            Err(RecvTimeoutError::Disconnected) => break,
        }
    }
}

/// 消费一包 PCM；shared/packet 为 WAV 状态和四声道裸数据，非法包计不完整。
fn consume_pcm(shared: &Shared, packet: &[u8])
{
    let samples = match decode_ws_pcm(packet)
    {
        Ok(samples) => samples,
        Err(_) => return reject_pcm(shared),
    };
    if !is_recording(shared)
    {
        return reject_pcm(shared);
    }
    if !write_samples(shared, &samples)
    {
        return;
    }
    let mut stats = lock(&shared.record.stats);
    let _ = stats.record_frame(&samples);
    drop(stats);
    emit_metrics(shared, false);
}

/// 把非法或非录音期间的包计为不完整；shared 为统计状态。
fn reject_pcm(shared: &Shared)
{
    lock(&shared.record.stats).record_incomplete_packet();
    emit_metrics(shared, false);
}

/// 写入双声道样本；shared/samples 为 WAV 状态和 jaudio 输出，返回是否成功。
fn write_samples(shared: &Shared, samples: &[i16]) -> bool
{
    let mut wav = lock(&shared.record.wav);
    let Some(slot) = wav.as_mut()
    else
    {
        drop(wav);
        reject_pcm(shared);
        return false;
    };
    if let Err(error) = slot.recorder.write_samples(samples)
    {
        lock(&shared.record.stats).record_incomplete_packet();
        emit_error(shared, "record", &format!("WAV 写入失败：{error}"));
        return false;
    }
    true
}

/// 创建本轮 WAV；shared/mode 为目录与 1/2 模式，返回文件创建结果。
pub(crate) fn open_wav(shared: &Shared, mode: u8) -> AudioResult
{
    close_wav(shared, "切换");
    let directory = shared.dir.join("wav");
    let (file, path) = crate::paths::create_output(&recording_path(&directory, mode))
        .map_err(|error| AudioError::Message(format!("创建录音文件失败: {error}")))?;
    let recorder = WavRecorder::from_file(file)
        .map_err(|error| AudioError::Message(format!("创建录音 WAV 失败 {}: {error}", path.display())))?;
    reset_round(shared);
    *lock(&shared.record.wav) = Some(WavSlot
    {
        recorder,
        path: path.clone(),
    });
    emit_audio(shared, "file", json!({ "path": path.to_string_lossy() }));
    Ok(())
}

/// 生成毫秒录音文件名；directory/mode 为 WAV 目录和模式，返回完整路径。
fn recording_path(directory: &Path, mode: u8) -> PathBuf
{
    let now = Local::now();
    let suffix = if mode == 1 { MODE_REF } else { MODE_OUT };
    let name = format!(
        "{}_{:03}_{suffix}.wav",
        now.format("%Y%m%d_%H%M%S"),
        now.timestamp_subsec_millis()
    );
    directory.join(name)
}

/// 清零本轮统计和计时；shared 为录音状态，不改变文件写入器。
fn reset_round(shared: &Shared)
{
    shared.record.recording.store(false, Ordering::Release);
    *lock(&shared.record.stats) = RecordStats::default();
    *lock(&shared.record.clock) = MetricsClock
    {
        started_at: Some(Instant::now()),
        last_emit: None,
    };
}

/// 设置是否接受设备 PCM；shared/recording 为状态和当前录音标志。
pub(crate) fn set_recording(shared: &Shared, recording: bool)
{
    shared.record.recording.store(recording, Ordering::Release);
}

/// 标记异常断线；shared 为统计状态，本轮之后不能判完整。
pub(crate) fn mark_aborted(shared: &Shared)
{
    lock(&shared.record.stats).mark_aborted();
}

/// 关闭当前 WAV；shared/reason 为文件状态和停止/断线等原因，总是发布关闭结果。
pub(crate) fn close_wav(shared: &Shared, reason: &str)
{
    set_recording(shared, false);
    let slot = lock(&shared.record.wav).take();
    let Some(slot) = slot
    else
    {
        return;
    };
    if let Err(error) = slot.recorder.close()
    {
        lock(&shared.record.stats).record_incomplete_packet();
        emit_error(shared, "record", &format!("WAV 关闭失败：{error}"));
    }
    let complete = is_complete(shared);
    emit_audio(
        shared,
        "file_closed",
        json!
        ({
            "path": slot.path.to_string_lossy(),
            "reason": reason,
            "complete": complete,
        }),
    );
}

/// 返回本轮完整性；shared 为 jaudio 统计，六个条件全部由 RecordStats 判定。
pub(crate) fn is_complete(shared: &Shared) -> bool
{
    lock(&shared.record.stats).is_complete()
}

/// 发布指标快照；shared/force 为状态和是否忽略 250ms 节流。
pub(crate) fn emit_metrics(shared: &Shared, force: bool)
{
    let Some((stats, elapsed)) = metrics_snapshot(shared, force)
    else
    {
        return;
    };
    let rate = metrics_rate(&stats, elapsed);
    let payload = json!
    ({
        "frames": stats.frames,
        "pcm_bytes": stats.pcm_bytes,
        "seconds": stats.seconds(),
        "rate": rate,
        "sequence": stats.last_sequence,
        "gaps": stats.sequence_gaps,
        "incomplete": stats.incomplete_packets,
        "http_bytes": shared.playback.http_bytes.load(Ordering::Relaxed),
        "peaks": stats.channel_peaks,
        "rms": stats.rms(),
        "clips": stats.clip_counts,
        "queue_drops": stats.device.queue_drops,
        "ws_errors": stats.device.ws_errors,
        "complete": stats.is_complete(),
    });
    if force
    {
        emit_audio(shared, "metrics", payload);
    }
    else
    {
        try_emit_metrics(shared, payload);
    }
}

/// 计算全程平均 PCM 字节率；stats/elapsed 为统计和有效秒数，零计时时返回零。
fn metrics_rate(stats: &RecordStats, elapsed: f64) -> f64
{
    if elapsed <= 0.0
    {
        return 0.0;
    }
    stats.pcm_bytes as f64 / elapsed
}

/// 取得节流后的统计副本；shared/force 为时钟和强制标志，返回统计与 elapsed 秒。
fn metrics_snapshot(shared: &Shared, force: bool) -> Option<(RecordStats, f64)>
{
    let now = Instant::now();
    let mut clock = lock(&shared.record.clock);
    let due = clock
        .last_emit
        .map(|last| now.duration_since(last).as_millis() >= METRICS_INTERVAL_MS);
    if !force && due == Some(false)
    {
        return None;
    }
    clock.last_emit = Some(now);
    let elapsed = clock
        .started_at
        .map(|start| now.duration_since(start).as_secs_f64().max(0.001));
    let stats = lock(&shared.record.stats).clone();
    Some((stats, elapsed.unwrap_or(0.0)))
}
