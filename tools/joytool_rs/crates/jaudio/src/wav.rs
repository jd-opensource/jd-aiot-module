use std::fs::{self, File};
use std::io::BufWriter;
use std::path::{Path, PathBuf};

use hound::{SampleFormat, WavReader, WavSpec, WavWriter};
use tempfile::{Builder, NamedTempFile};

use crate::resample::resample_to_16k;
use crate::{AudioError, Result, SAMPLE_RATE};

const CHANNELS: u16 = 2;
const MONO_CHANNELS: u16 = 1;
const BITS_PER_SAMPLE: u16 = 16;
const SAMPLE_WIDTH: u16 = BITS_PER_SAMPLE / 8;

/// 已通过校验的源 WAV 信息；`converted_rate` 只在生成临时 16 kHz 文件时存在。
#[derive(Debug, Clone, PartialEq)]
pub struct WavInfo
{
    pub channels: u16,
    pub sample_width: u16,
    pub sample_rate: u32,
    pub frames: u32,
    pub seconds: f64,
    pub converted_rate: Option<u32>,
}

/// 16 kHz、双声道、16 bit 录音写入器；`close` 会写完整 WAV 头。
pub struct WavRecorder
{
    writer: WavWriter<BufWriter<File>>,
}

impl WavRecorder
{
    /// 创建录音 WAV；`path` 是目标文件，返回可写入双声道样本的写入器。
    pub fn create(path: impl AsRef<Path>) -> Result<Self>
    {
        Self::from_file(File::create(path)?)
    }

    /// 将已打开的 file 作为录音输出；返回写完 WAV 头的双声道写入器或 I/O 错误。
    pub fn from_file(file: File) -> Result<Self>
    {
        Ok(Self
        {
            writer: WavWriter::new(BufWriter::new(file), stereo_spec())?,
        })
    }

    /// 写入交织双声道样本；`samples` 是 CH0/CH1 数据，奇数长度会被拒绝。
    pub fn write_samples(&mut self, samples: &[i16]) -> Result<()>
    {
        // 双声道必须成对写入，避免尾样本破坏后续声道排列。
        if samples.len() % CHANNELS as usize != 0
        {
            return Err(AudioError::InvalidPcmLength);
        }
        for sample in samples
        {
            self.writer.write_sample(*sample)?;
        }
        Ok(())
    }

    /// 正常关闭并回写 WAV 长度；无参数，返回最终写入结果。
    pub fn close(self) -> Result<()>
    {
        self.writer.finalize()?;
        Ok(())
    }
}

/// 已选择的播放文件；临时文件随此值删除，原始用户文件始终保留。
pub struct SelectedWav
{
    source: PathBuf,
    playback: PathBuf,
    info: WavInfo,
    _temporary: Option<NamedTempFile>,
}

impl SelectedWav
{
    /// 返回原始文件路径；无参数，路径已规范化。
    pub fn source_path(&self) -> &Path
    {
        &self.source
    }

    /// 返回实际播放路径；无参数，非 16 kHz 输入时指向临时文件。
    pub fn playback_path(&self) -> &Path
    {
        &self.playback
    }

    /// 返回源 WAV 信息与可选转换率；无参数。
    pub fn info(&self) -> &WavInfo
    {
        &self.info
    }

    /// 判断当前是否使用临时转换文件；无参数，返回是否发生重采样。
    pub fn is_converted(&self) -> bool
    {
        self._temporary.is_some()
    }
}

/// 校验并选择播放 WAV；`path` 是用户文件，返回原文件或临时 16 kHz 文件的持有者。
pub fn select_wav(path: impl AsRef<Path>) -> Result<SelectedWav>
{
    let info = validate_wav(path.as_ref())?;
    let source = fs::canonicalize(path)?;

    // 原生 16 kHz 文件直接播放，不创建额外副本。
    if info.sample_rate == SAMPLE_RATE
    {
        return Ok(SelectedWav
        {
            playback: source.clone(),
            source,
            info,
            _temporary: None,
        });
    }

    let temporary = convert_valid_wav(&source, info.sample_rate)?;
    let playback = temporary.path().to_path_buf();
    let mut converted_info = info;
    converted_info.converted_rate = Some(SAMPLE_RATE);
    Ok(SelectedWav
    {
        source,
        playback,
        info: converted_info,
        _temporary: Some(temporary),
    })
}

/// 校验未压缩 16 bit 单声道 WAV；`path` 是源文件，返回格式、帧数和时长。
pub fn validate_wav(path: impl AsRef<Path>) -> Result<WavInfo>
{
    let reader = WavReader::open(path)?;
    let spec = reader.spec();
    let info = WavInfo
    {
        channels: spec.channels,
        sample_width: spec.bits_per_sample / 8,
        sample_rate: spec.sample_rate,
        frames: reader.duration(),
        seconds: reader.duration() as f64 / spec.sample_rate.max(1) as f64,
        converted_rate: None,
    };

    validate_spec(spec, info.sample_width)?;
    Ok(info)
}

/// 校验播放格式；`spec` 是 WAV 头，`sample_width` 是字节宽度，返回是否接受。
fn validate_spec(spec: WavSpec, sample_width: u16) -> Result<()>
{
    // 与 Python 顺序一致，先拒绝多声道文件。
    if spec.channels != MONO_CHANNELS
    {
        return Err(AudioError::InvalidWav(format!(
            "播放仅支持单声道 WAV；当前文件为 {} 声道，请先转换为单声道",
            spec.channels
        )));
    }

    // 浮点及其他非整数编码不能作为未压缩 16 bit PCM 播放。
    if spec.sample_format != SampleFormat::Int
    {
        return Err(AudioError::InvalidWav("播放仅支持未压缩 PCM WAV".into()));
    }

    // 采样宽度不是 16 bit 时拒绝直接读取为 `i16`。
    if sample_width != SAMPLE_WIDTH
    {
        return Err(AudioError::InvalidWav(format!(
            "播放仅支持16bit PCM WAV；当前文件为 {}bit",
            spec.bits_per_sample
        )));
    }

    // 零采样率不能计算有效的播放时长或重采样位置。
    if spec.sample_rate == 0
    {
        return Err(AudioError::InvalidWav("WAV 采样率无效".into()));
    }
    Ok(())
}

/// 把已校验文件转为临时 16 kHz WAV；参数是路径和源采样率，返回自动删除的临时文件。
fn convert_valid_wav(path: &Path, source_rate: u32) -> Result<NamedTempFile>
{
    let samples = read_mono_samples(path)?;
    let converted = resample_to_16k(&samples, source_rate)?;
    let output = Builder::new().prefix("joytool_play_").suffix(".wav").tempfile()?;
    write_mono(output.reopen()?, &converted)?;
    Ok(output)
}

/// 读取已校验单声道 WAV；`path` 是源文件，返回全部有符号 16 bit 样本。
fn read_mono_samples(path: &Path) -> Result<Vec<i16>>
{
    let mut reader = WavReader::open(path)?;
    Ok(reader.samples::<i16>().collect::<std::result::Result<Vec<_>, _>>()?)
}

/// 向打开的文件写单声道 16 kHz WAV；`file` 是输出句柄，`samples` 是全部样本。
fn write_mono(file: File, samples: &[i16]) -> Result<()>
{
    let mut writer = WavWriter::new(BufWriter::new(file), mono_spec())?;
    for sample in samples
    {
        writer.write_sample(*sample)?;
    }
    writer.finalize()?;
    Ok(())
}

/// 返回录音 WAV 固定格式；无参数。
fn stereo_spec() -> WavSpec
{
    WavSpec
    {
        channels: CHANNELS,
        sample_rate: SAMPLE_RATE,
        bits_per_sample: BITS_PER_SAMPLE,
        sample_format: SampleFormat::Int,
    }
}

/// 返回临时播放 WAV 固定格式；无参数。
fn mono_spec() -> WavSpec
{
    WavSpec
    {
        channels: MONO_CHANNELS,
        sample_rate: SAMPLE_RATE,
        bits_per_sample: BITS_PER_SAMPLE,
        sample_format: SampleFormat::Int,
    }
}

#[cfg(test)]
mod tests
{
    use super::*;
    use crate::pcm::{decode_ws_pcm, WS_PCM_FRAME_BYTES};
    use tempfile::tempdir;

    // 用生产写入函数构造单声道测试文件；参数是路径、采样率和样本。
    fn write_test_mono(path: &Path, rate: u32, samples: &[i16])
    {
        let file = File::create(path).expect("测试 WAV 应创建成功");
        if rate == SAMPLE_RATE
        {
            write_mono(file, samples).expect("16 kHz 测试 WAV 应写入成功");
            return;
        }
        let spec = WavSpec
        {
            sample_rate: rate,
            ..mono_spec()
        };
        let mut writer = WavWriter::new(BufWriter::new(file), spec).expect("写入器应创建成功");
        for sample in samples
        {
            writer.write_sample(*sample).expect("测试样本应写入成功");
        }
        writer.finalize().expect("测试 WAV 应关闭成功");
    }

    #[test]
    // 双声道 16 kHz 文件关闭后，格式和全部样本应精确往返。
    fn writes_and_reads_stereo_wav_roundtrip()
    {
        let directory = tempdir().expect("临时目录应创建成功");
        let path = directory.path().join("roundtrip.wav");
        let samples = [-32768, 32767, 0, -1, 1234, -2345];
        {
            let mut recorder = WavRecorder::create(&path).expect("录音 WAV 应创建成功");
            recorder.write_samples(&samples).expect("双声道样本应写入成功");
            recorder.close().expect("录音 WAV 应正常关闭");
        }
        let mut reader = WavReader::open(&path).expect("已关闭 WAV 应可读取");
        assert_eq!(reader.spec(), stereo_spec());
        let read = reader.samples::<i16>().collect::<std::result::Result<Vec<_>, _>>().unwrap();
        assert_eq!(read, samples);
    }

    #[test]
    // 当前 2048 字节裸 PCM 直通 WAV 后应减半为 1024 字节并计一帧。
    fn writes_current_ws_pcm_and_updates_metrics()
    {
        let directory = tempdir().expect("临时目录应创建成功");
        let path = directory.path().join("ws_pcm.wav");
        let samples = decode_ws_pcm(&vec![0_u8; WS_PCM_FRAME_BYTES]).expect("裸 PCM 应解码成功");
        let mut stats = crate::RecordStats::default();
        {
            let mut recorder = WavRecorder::create(&path).expect("录音 WAV 应创建成功");
            recorder.write_samples(&samples).expect("双声道样本应写入成功");
            stats.record_frame(&samples).expect("写盘后的样本应累计成功");
            recorder.close().expect("录音 WAV 应正常关闭");
        }
        assert_eq!(stats.frames, 1);
        assert_eq!(stats.pcm_bytes, 1024);
        assert_eq!(WavReader::open(&path).unwrap().duration(), 256);
    }

    #[test]
    // 奇数样本数会破坏双声道排列，写入器应拒绝。
    fn recorder_rejects_odd_sample_count()
    {
        let directory = tempdir().expect("临时目录应创建成功");
        let path = directory.path().join("odd.wav");
        let mut recorder = WavRecorder::create(&path).expect("录音 WAV 应创建成功");
        assert!(matches!(recorder.write_samples(&[1]), Err(AudioError::InvalidPcmLength)));
        recorder.close().expect("空 WAV 应正常关闭");
    }

    #[test]
    // 合法单声道文件应返回源格式和正确时长。
    fn validates_uncompressed_mono_16bit_wav()
    {
        let directory = tempdir().expect("临时目录应创建成功");
        let path = directory.path().join("valid.wav");
        write_test_mono(&path, 8000, &[0, 1000, -1000, 2000]);
        let info = validate_wav(&path).expect("合法 WAV 应通过校验");
        assert_eq!(info.channels, 1);
        assert_eq!(info.sample_width, 2);
        assert_eq!(info.sample_rate, 8000);
        assert_eq!(info.frames, 4);
        assert_eq!(info.seconds, 4.0 / 8000.0);
    }

    #[test]
    // 双声道录音 WAV 不能作为单声道播放源。
    fn rejects_stereo_playback_wav()
    {
        let directory = tempdir().expect("临时目录应创建成功");
        let path = directory.path().join("stereo.wav");
        let recorder = WavRecorder::create(&path).expect("录音 WAV 应创建成功");
        recorder.close().expect("录音 WAV 应正常关闭");
        assert!(validate_wav(&path).unwrap_err().to_string().contains("单声道"));
    }

    #[test]
    // 8 bit 单声道 PCM 不符合 16 bit 播放要求。
    fn rejects_non_16bit_wav()
    {
        let directory = tempdir().expect("临时目录应创建成功");
        let path = directory.path().join("8bit.wav");
        let spec = WavSpec
        {
            bits_per_sample: 8,
            ..mono_spec()
        };
        let mut writer = WavWriter::create(&path, spec).expect("8 bit WAV 应创建成功");
        writer.write_sample(1_i8).expect("8 bit 样本应写入成功");
        writer.finalize().expect("8 bit WAV 应关闭成功");
        assert!(validate_wav(&path).unwrap_err().to_string().contains("16bit"));
    }

    #[test]
    // 32 bit 浮点 WAV 不是要求的未压缩整数 PCM。
    fn rejects_float_wav()
    {
        let directory = tempdir().expect("临时目录应创建成功");
        let path = directory.path().join("float.wav");
        let spec = WavSpec {
            bits_per_sample: 32,
            sample_format: SampleFormat::Float,
            ..mono_spec()
        };
        let mut writer = WavWriter::create(&path, spec).expect("浮点 WAV 应创建成功");
        writer.write_sample(0.5_f32).expect("浮点样本应写入成功");
        writer.finalize().expect("浮点 WAV 应关闭成功");
        assert!(validate_wav(&path).unwrap_err().to_string().contains("未压缩"));
    }

    #[test]
    // 原生 16 kHz 文件直接选择，不生成临时转换文件。
    fn selects_native_16k_without_conversion()
    {
        let directory = tempdir().expect("临时目录应创建成功");
        let path = directory.path().join("native.wav");
        write_test_mono(&path, 16000, &[1, 2, 3]);
        let selected = select_wav(&path).expect("原生 WAV 应选择成功");
        assert!(!selected.is_converted());
        assert_eq!(selected.source_path(), selected.playback_path());
        assert_eq!(selected.info().converted_rate, None);
    }

    #[test]
    // 8 kHz 文件选择后应生成 16 kHz 单声道临时 WAV 和插值样本。
    fn converts_selected_wav_to_temporary_16k()
    {
        let directory = tempdir().expect("临时目录应创建成功");
        let path = directory.path().join("8k.wav");
        write_test_mono(&path, 8000, &[0, 1000]);
        let selected = select_wav(&path).expect("非 16 kHz WAV 应转换成功");
        assert!(selected.is_converted());
        assert_ne!(selected.source_path(), selected.playback_path());
        assert_eq!(selected.info().converted_rate, Some(16000));
        let mut reader = WavReader::open(selected.playback_path()).expect("临时 WAV 应可读取");
        assert_eq!(reader.spec(), mono_spec());
        let read = reader.samples::<i16>().collect::<std::result::Result<Vec<_>, _>>().unwrap();
        assert_eq!(read, [0, 500, 1000, 1000]);
    }

    #[test]
    // 选择值删除时只清理转换文件，用户原文件仍存在。
    fn removes_only_temporary_file_on_drop()
    {
        let directory = tempdir().expect("临时目录应创建成功");
        let path = directory.path().join("source.wav");
        write_test_mono(&path, 8000, &[0, 1000]);
        let temporary_path;
        {
            let selected = select_wav(&path).expect("WAV 应转换成功");
            temporary_path = selected.playback_path().to_path_buf();
            assert!(temporary_path.exists());
        }
        assert!(!temporary_path.exists());
        assert!(path.exists());
    }
}
