/* ========================== jaudio 框架卡 ==========================
 * 职责：WS 裸 PCM 解析、设备统计、WAV 录制与播放源选择、单文件 HTTP 映射。
 *
 *   来源（入口 6）                  关键链路（本模块）                         去向（出口 6）
 * ① WS 二进制 ─► pcm::decode_ws_pcm ─► CH0/CH1 ─► 双声道 i16
 * ② stats JSON ─► RecordStats::update_stats_json ─► 序号 / 缺失 / 设备错误
 * ③ 双声道 i16 ─► WavRecorder::write_samples ─► close ─► 16 kHz 双声道 WAV
 * ④ 双声道 i16 ─► RecordStats::record_frame ─► rms / is_complete ─► 质量快照
 * ⑤ 用户 WAV ─► select_wav ─[前置条件]─► resample_to_16k ─► 原文件或临时 WAV
 * ⑥ HTTP 请求目标 ─► SingleFileMapping::resolve ─► 唯一规范化文件
 *
 * [前置条件] 未压缩 16 bit 单声道；仅非 16 kHz 输入执行线性插值。
 * 时序：WS 裸 PCM ─► 取前两路 ─► 写 WAV / 累计指标 ─► 正常关闭 ─► 完整性判断。
 * 文件职责：pcm.rs 当前裸 PCM | stats.rs 设备与质量指标 | resample.rs 插值。
 * 文件职责：wav.rs 文件 | http.rs 单文件映射 | error.rs 错误 | lib.rs 导出。
 * 兼容边界：rpcm.rs 仅额外兼容测试，不在当前 WS 数据流，不提供当前序号。
 * ==================================================================== */
#![forbid(unsafe_code)]

pub mod error;
pub mod http;
pub mod pcm;
pub mod resample;
pub mod rpcm;
pub mod stats;
pub mod wav;

pub use error::{AudioError, Result};
pub use http::{SingleFileMapping, WAV_CACHE_CONTROL, WAV_CONTENT_TYPE};
pub use pcm::decode_ws_pcm;
pub use resample::resample_to_16k;
pub use rpcm::{parse_rpcm, RpcmFrame};
pub use stats::{DeviceStats, RecordStats};
pub use wav::{select_wav, validate_wav, SelectedWav, WavInfo, WavRecorder};

/// 录音与播放共用的固定采样率，单位为 Hz。
pub const SAMPLE_RATE: u32 = 16000;
