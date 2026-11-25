use serde_json::{Map, Value};

use crate::pcm::{OUTPUT_CHANNELS, SAMPLE_BYTES};
use crate::{AudioError, Result, SAMPLE_RATE};

const CLIP_THRESHOLD: u32 = i16::MAX as u32;

/// 设备上报的最新统计；字段分别对应 `upFrames/sequenceGaps/queueDrops/wsErrors`。
#[derive(Debug, Default, Clone, Copy, PartialEq, Eq)]
pub struct DeviceStats
{
    pub up_frames: u64,
    pub sequence_gaps: u64,
    pub queue_drops: u64,
    pub ws_errors: u64,
}

/// 一轮录音的质量统计；序号与序号缺失只来自设备 JSON，不从 PCM 字节推测。
#[derive(Debug, Default, Clone, PartialEq)]
pub struct RecordStats
{
    pub frames: u64,
    pub pcm_bytes: u64,
    pub sequence_gaps: u64,
    pub incomplete_packets: u64,
    pub last_sequence: Option<u64>,
    pub channel_peaks: [u32; OUTPUT_CHANNELS],
    pub clip_counts: [u64; OUTPUT_CHANNELS],
    pub device: DeviceStats,
    pub aborted: bool,
    channel_square_sums: [u128; OUTPUT_CHANNELS],
    channel_samples: u64,
}

/// 从统计对象读取一个非负整数；`stats` 是 JSON 对象，`key` 是字段名。
fn read_count(stats: &Map<String, Value>, key: &str) -> Result<Option<u64>>
{
    let Some(value) = stats.get(key)
    else
    {
        return Ok(None);
    };
    let count = value.as_u64().ok_or_else(||
    {
        AudioError::InvalidStats(format!("设备统计 {key} 必须是非负整数"))
    })?;
    Ok(Some(count))
}

/// 按 Python 规则选择统计对象；`data` 是完整 JSON 消息，返回根对象或 `stats` 子对象。
fn stats_object(data: &Value) -> Option<&Map<String, Value>>
{
    let is_stats_event = data.get("type").and_then(Value::as_str) == Some("event")
        && data.get("event").and_then(Value::as_str) == Some("stats");

    // 只有 event=stats 使用整个根对象，其它消息只看对象形式的 stats 字段。
    if is_stats_event
    {
        return data.as_object();
    }
    data.get("stats").and_then(Value::as_object)
}

impl RecordStats
{
    /// 成功写入一包后累计双声道样本；`samples` 按 CH0/CH1 交织，无序号参数。
    pub fn record_frame(&mut self, samples: &[i16]) -> Result<()>
    {
        // 空帧或缺少另一个声道的尾样本不更新帧数和电平。
        if samples.is_empty() || samples.len() % OUTPUT_CHANNELS != 0
        {
            self.incomplete_packets += 1;
            return Err(AudioError::InvalidPcmLength);
        }

        for stereo in samples.chunks_exact(OUTPUT_CHANNELS)
        {
            for channel in 0..OUTPUT_CHANNELS
            {
                let sample = stereo[channel];
                let magnitude = u32::from(sample.unsigned_abs());
                self.channel_peaks[channel] = self.channel_peaks[channel].max(magnitude);
                self.channel_square_sums[channel] += u128::from(magnitude) * u128::from(magnitude);
                self.clip_counts[channel] += u64::from(magnitude >= CLIP_THRESHOLD);
            }
        }
        self.channel_samples += (samples.len() / OUTPUT_CHANNELS) as u64;
        self.frames += 1;
        self.pcm_bytes += (samples.len() * SAMPLE_BYTES) as u64;
        Ok(())
    }

    /// 保存完整设备快照；`device` 含四个统计字段，显示序号为 `max(0, upFrames-1)`。
    pub fn set_device_stats(&mut self, device: DeviceStats)
    {
        self.sequence_gaps = device.sequence_gaps;
        self.last_sequence = Some(device.up_frames.saturating_sub(1));
        self.device = device;
    }

    /// 更新 JSON 中实际出现的设备字段；`stats` 是已选出的对象，缺失字段保留旧值。
    fn update_stats_map(&mut self, stats: &Map<String, Value>) -> Result<()>
    {
        let up_frames = read_count(stats, "upFrames")?;
        let gaps = read_count(stats, "sequenceGaps")?;
        let drops = read_count(stats, "queueDrops")?;
        let errors = read_count(stats, "wsErrors")?;

        // upFrames 存在时才更新显示序号，零也按 Python 显示为序号零。
        if let Some(value) = up_frames
        {
            self.device.up_frames = value;
            self.last_sequence = Some(value.saturating_sub(1));
        }

        // sequenceGaps 存在时覆盖旧值，不累加，也不从 PCM 包号推算。
        if let Some(value) = gaps
        {
            self.device.sequence_gaps = value;
            self.sequence_gaps = value;
        }
        if let Some(value) = drops
        {
            self.device.queue_drops = value;
        }
        if let Some(value) = errors
        {
            self.device.ws_errors = value;
        }
        Ok(())
    }

    /// 更新 WS 文本里的设备统计；`message` 是完整 JSON，返回是否找到统计对象。
    pub fn update_stats_json(&mut self, message: &str) -> Result<bool>
    {
        let data: Value = serde_json::from_str(message)
            .map_err(|_| AudioError::InvalidStats("收到无效 WebSocket JSON".into()))?;
        let Some(stats) = stats_object(&data)
        else
        {
            return Ok(false);
        };
        self.update_stats_map(stats)?;
        Ok(true)
    }

    /// 记录无法解析或写入的包；无参数，计数加一。
    pub fn record_incomplete_packet(&mut self)
    {
        self.incomplete_packets += 1;
    }

    /// 标记异常断线；无参数，此后本轮录音不能判为完整。
    pub fn mark_aborted(&mut self)
    {
        self.aborted = true;
    }

    /// 计算双声道均方根；无参数，没有样本时两路都返回零。
    pub fn rms(&self) -> [f64; OUTPUT_CHANNELS]
    {
        // 没有样本时避免除零，并与 Python 指标保持一致。
        if self.channel_samples == 0
        {
            return [0.0; OUTPUT_CHANNELS];
        }
        std::array::from_fn(|channel|
        {
            (self.channel_square_sums[channel] as f64 / self.channel_samples as f64).sqrt()
        })
    }

    /// 计算已写双声道 PCM 时长；无参数，返回秒数。
    pub fn seconds(&self) -> f64
    {
        self.pcm_bytes as f64 / (SAMPLE_RATE * OUTPUT_CHANNELS as u32 * SAMPLE_BYTES as u32) as f64
    }

    /// 判断本轮是否完整；无参数，收到数据且 PC、设备均无丢失才返回真。
    pub fn is_complete(&self) -> bool
    {
        // 完全没收到有效帧或连接异常中断时直接判不完整。
        if self.frames == 0 || self.aborted
        {
            return false;
        }
        let losses = [
            self.sequence_gaps,
            self.incomplete_packets,
            self.device.queue_drops,
            self.device.ws_errors,
        ];
        losses.iter().all(|count| *count == 0)
    }
}

#[cfg(test)]
mod tests
{
    use super::*;

    #[test]
    // 空样本和单声道尾样本都计不完整，不计有效帧。
    fn rejects_incomplete_sample_buffers()
    {
        let mut stats = RecordStats::default();
        for samples in [&[][..], &[1][..]]
        {
            assert!(matches!(stats.record_frame(samples), Err(AudioError::InvalidPcmLength)));
        }
        assert_eq!(stats.incomplete_packets, 2);
        assert_eq!(stats.frames, 0);
    }

    #[test]
    // 峰值覆盖 -32768，正负满幅都计削波，平方和用于 RMS。
    fn calculates_peak_rms_and_clip_boundaries()
    {
        let mut stats = RecordStats::default();
        stats.record_frame(&[-32768, 32767, 3, 4]).expect("边界样本应有效");
        assert_eq!(stats.channel_peaks, [32768, 32767]);
        assert_eq!(stats.clip_counts, [1, 1]);
        let expected = ((32768_f64 * 32768.0 + 9.0) / 2.0).sqrt();
        assert!((stats.rms()[0] - expected).abs() < 1e-9);
        assert_eq!(stats.pcm_bytes, 8);
    }

    #[test]
    // 没有样本时 RMS 和时长为零，3/4 电平应精确往返。
    fn calculates_zero_and_simple_rms()
    {
        let mut stats = RecordStats::default();
        assert_eq!(stats.rms(), [0.0, 0.0]);
        stats.record_frame(&[3, 4, 3, 4]).expect("样本应有效");
        assert_eq!(stats.rms(), [3.0, 4.0]);
        assert_eq!(stats.seconds(), 8.0 / 64000.0);
    }

    #[test]
    // 嵌套 stats 应更新 upFrames 和缺失数，显示序号是 upFrames 减一。
    fn reads_nested_stats_and_derives_sequence()
    {
        let mut stats = RecordStats::default();
        let updated = stats.update_stats_json(r#"{"stats":{"upFrames":8,"sequenceGaps":2}}"#);
        assert!(updated.expect("合法统计 JSON 应解析成功"));
        assert_eq!(stats.last_sequence, Some(7));
        assert_eq!(stats.sequence_gaps, 2);
        assert_eq!(stats.device.up_frames, 8);
    }

    #[test]
    // 根 stats 事件只更新出现的字段，未出现的序号与缺失数保持旧值。
    fn reads_root_stats_and_preserves_missing_fields()
    {
        let mut stats = RecordStats::default();
        stats.update_stats_json(r#"{"stats":{"upFrames":8,"sequenceGaps":2}}"#).unwrap();
        let updated = stats.update_stats_json(
            r#"{"type":"event","event":"stats","queueDrops":3,"wsErrors":4}"#,
        );
        assert!(updated.expect("根统计事件应解析成功"));
        assert_eq!(stats.last_sequence, Some(7));
        assert_eq!(stats.sequence_gaps, 2);
        assert_eq!(stats.device.queue_drops, 3);
        assert_eq!(stats.device.ws_errors, 4);
    }

    #[test]
    // upFrames 为零也显示序号零，后续 sequenceGaps 为零会覆盖旧缺失数。
    fn uses_zero_up_frames_and_latest_gaps()
    {
        let mut stats = RecordStats::default();
        stats.update_stats_json(
            r#"{"type":"event","event":"stats","upFrames":0,"sequenceGaps":9}"#,
        ).unwrap();
        assert_eq!(stats.last_sequence, Some(0));
        assert_eq!(stats.sequence_gaps, 9);
        stats.update_stats_json(r#"{"stats":{"sequenceGaps":0}}"#).unwrap();
        assert_eq!(stats.last_sequence, Some(0));
        assert_eq!(stats.sequence_gaps, 0);
    }

    #[test]
    // 非统计消息不改状态，非法 JSON 返回 Python 对应错误文案。
    fn ignores_non_stats_and_rejects_invalid_json()
    {
        let mut stats = RecordStats::default();
        assert!(!stats.update_stats_json(r#"{"type":"response"}"#).unwrap());
        assert_eq!(stats.last_sequence, None);
        let error = stats.update_stats_json("not json").unwrap_err();
        assert_eq!(error.to_string(), "收到无效 WebSocket JSON");
    }

    #[test]
    // 有效数据且无丢失才完整，任一包不完整都会改变结论。
    fn checks_local_completeness()
    {
        let mut stats = RecordStats::default();
        assert!(!stats.is_complete());
        stats.record_frame(&[0, 0]).expect("样本应有效");
        assert!(stats.is_complete());
        stats.record_incomplete_packet();
        assert!(!stats.is_complete());
    }

    #[test]
    // 设备序号缺口、队列丢弃和 WS 错误分别破坏完整性。
    fn checks_device_losses()
    {
        for device in [
            DeviceStats
            {
                up_frames: 1,
                sequence_gaps: 1,
                queue_drops: 0,
                ws_errors: 0,
            },
            DeviceStats
            {
                up_frames: 1,
                sequence_gaps: 0,
                queue_drops: 1,
                ws_errors: 0,
            },
            DeviceStats
            {
                up_frames: 1,
                sequence_gaps: 0,
                queue_drops: 0,
                ws_errors: 1,
            },
        ]
        {
            let mut stats = RecordStats::default();
            stats.record_frame(&[0, 0]).expect("样本应有效");
            stats.set_device_stats(device);
            assert!(!stats.is_complete());
        }
    }

    #[test]
    // PC 包数与设备 upFrames 不相等本身不影响完整性。
    fn does_not_compare_frame_count_with_up_frames()
    {
        let mut stats = RecordStats::default();
        stats.record_frame(&[0, 0]).expect("样本应有效");
        stats.set_device_stats(DeviceStats
        {
            up_frames: 99,
            ..DeviceStats::default()
        });
        assert!(stats.is_complete());
    }

    #[test]
    // 异常断线即使没有其他计数也不能判完整。
    fn rejects_aborted_recording()
    {
        let mut stats = RecordStats::default();
        stats.record_frame(&[0, 0]).expect("样本应有效");
        stats.mark_aborted();
        assert!(!stats.is_complete());
    }
}
