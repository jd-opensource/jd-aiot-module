/* ========================== TTS 合成框架卡 ==========================
 * 职责：管理单条/批量合成队列、MP3 字节、5 秒空闲判断和结果文件。
 *
 * 来源（入口 5）          关键链路（本模块）                       去向（出口 3）
 * ① 单条文本 ───────► prepare_single ─► SynthState::start ──────► 当前请求
 * ② 批量文本 ───────► prepare_batch ─► SynthState::start ───────► 请求队列
 * ③ BINARY 字节 ────► append_audio ─[当前条未结束]─► 短音频用内存，长音频转临时文件
 * ④ TTS_COMPLETE/超时 ─► finish_current ─► create_output ─► advance ► 下一条
 * ⑤ 试听路径 ──────► last_path ────────────────────────────────► AudioPlayer
 *
 * [前置条件] 每条请求从发起时计时；最近一帧超过 5 秒才结束当前条
 * 时序：参数更新 → 发送文本 → 收 BINARY → 保存 → 队列推进 → 完成
 * 文件职责：synth.rs 不访问 WSS 和声卡，便于离线验证全部状态转换。
 * ====================================================================== */

use jcloud::VoiceConfig;
use std::collections::VecDeque;
#[cfg(test)]
use std::fs;
use std::io::{self, Seek, Write};
use tempfile::{spooled_tempfile, SpooledTempFile};
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

pub(crate) const SYNTH_IDLE_TIMEOUT: Duration = Duration::from_secs(5);
const SYNTH_MEMORY_BYTES: usize = 64 * 1024; // 单条音频超过此长度后用自动清理的临时文件收集。
const DEFAULT_VOICE_ID: &str = "40228";
const DEFAULT_SAMPLE_RATE: u32 = 16_000;
const DEFAULT_VOICE_SPEED: f64 = 1.0;
const DEFAULT_VOICE_VOLUME: f64 = 5.0;
const DEFAULT_EMOTION: &str = "0";

/// 一次或一批合成共用的引擎参数。
#[derive(Clone, Debug, PartialEq)]
pub struct SynthParams {
    pub sample_rate: u32,
    pub voice_speed: f64,
    pub voice_volume: f64,
    pub voice_id: String,
    pub pitch: Option<f64>,
    pub emotion: Option<String>,
}

#[derive(Clone)]
pub(crate) struct SynthRequest {
    pub(crate) index: usize,
    pub(crate) text: String,
    pub(crate) params: SynthParams,
}

pub(crate) enum SynthSave {
    Empty { index: usize },
    Saved { index: usize, path: PathBuf, bytes: u64 },
    Failed { index: usize, error: String },
}

pub(crate) struct SynthState {
    queue: VecDeque<String>,
    params: SynthParams,
    active: bool,
    completed: bool,
    index: usize,
    current_text: String,
    buffer: io::Result<SpooledTempFile>, // 当前条的音频或写入错误，取消与完成时立即释放。
    last_audio: Instant,
    last_path: Option<PathBuf>,
}

impl Default for SynthParams {
    fn default() -> Self
    {
        Self {
            sample_rate: DEFAULT_SAMPLE_RATE,
            voice_speed: DEFAULT_VOICE_SPEED,
            voice_volume: DEFAULT_VOICE_VOLUME,
            voice_id: DEFAULT_VOICE_ID.to_string(),
            pitch: Some(0.0),
            emotion: Some(DEFAULT_EMOTION.to_string()),
        }
    }
}

impl SynthParams {
    /// 把界面字符串转成引擎参数；数值非法时返回错误，空值使用页面默认值。
    pub fn from_ui(
        sample_rate: &str,
        voice_speed: &str,
        voice_volume: &str,
        voice_id: &str,
        pitch: &str,
        emotion: &str,
    ) -> Result<Self, String>
    {
        let defaults = Self::default();
        let sample_rate = parse_number(sample_rate, defaults.sample_rate, "采样率")?;
        let voice_speed = parse_number(voice_speed, defaults.voice_speed, "语速")?;
        let voice_volume = parse_number(voice_volume, defaults.voice_volume, "音量")?;
        let pitch = Some(parse_number(pitch, 0.0, "音调")?); // Python 页面把空输入归为 0，而不是省略报文字段。
        Ok(Self {
            sample_rate,
            voice_speed,
            voice_volume,
            voice_id: parse_voice_id(voice_id),
            pitch,
            emotion: Some(parse_emotion(emotion)),
        })
    }

    /// 生成每条合成前发送的 VoiceConfig，pitch/emotion 不属于该报文。
    pub(crate) fn voice_config(&self) -> VoiceConfig
    {
        VoiceConfig {
            sample_rate: Some(self.sample_rate),
            voice_speed: Some(self.voice_speed),
            voice_volume: Some(self.voice_volume),
            voice_id: Some(self.voice_id.clone()),
            role_code: None,
        }
    }
}

impl SynthState {
    /// 建立空合成状态；last_audio 仅在开始当前条后参与判断。
    pub(crate) fn new() -> Self
    {
        Self {
            queue: VecDeque::new(),
            params: SynthParams::default(),
            active: false,
            completed: false,
            index: 0,
            current_text: String::new(),
            buffer: Ok(spooled_tempfile(SYNTH_MEMORY_BYTES)),
            last_audio: Instant::now(),
            last_path: None,
        }
    }

    /// 用新队列替换旧合成并返回首条请求；保留上次成功路径供试听。
    pub(crate) fn start(
        &mut self,
        texts: VecDeque<String>,
        params: SynthParams,
        now: Instant,
    ) -> Option<SynthRequest>
    {
        self.queue = texts;
        self.params = params;
        self.index = 0;
        self.advance(now)
    }

    /// 当前条已结束或尚未开始时可推进；队列耗尽后 active 变为 false。
    pub(crate) fn advance(&mut self, now: Instant) -> Option<SynthRequest>
    {
        let Some(text) = self.queue.pop_front() else {
            self.active = false;
            self.current_text = String::new(); // 完成后不保留最后一条长文本和空队列的容量。
            self.queue = VecDeque::new();
            return None;
        };
        self.index += 1;
        self.active = true;
        self.completed = false;
        self.buffer = Ok(spooled_tempfile(SYNTH_MEMORY_BYTES)); // 新条目不继承上一条数据或失败状态。
        self.current_text = text.clone();
        self.last_audio = now;
        Some(SynthRequest {
            index: self.index,
            text,
            params: self.params.clone(),
        })
    }

    /// 收集 data 中的模拟或服务端音频字节，以 now 更新超时；返回该帧是否属于正在合成的条目。
    pub(crate) fn append_audio(&mut self, data: &[u8], now: Instant) -> bool
    {
        // 非合成或当前条已结束时，字节应交给普通对话播放器。
        if !self.active || self.completed
        {
            return false;
        }
        if let Ok(buffer) = &mut self.buffer // 已出错的条目仍消费后续帧，但不重试写入或回退到播放器。
        {
            if let Err(error) = buffer.write_all(data) // 达到阈值后临时文件无法创建或写满，结束时上报一次。
            {
                self.buffer = Err(error);
            }
        }
        self.last_audio = now;
        true
    }

    /// 最近一帧距今严格超过 5 秒时报告当前条超时。
    pub(crate) fn is_timed_out(&self, now: Instant) -> bool
    {
        self.active && !self.completed && now.duration_since(self.last_audio) > SYNTH_IDLE_TIMEOUT
    }

    /// 仅一次保存当前条到 mp3_dir；返回结果，非活动或已完成时为 None。空音频不覆盖最后成功路径。
    pub(crate) fn finish_current(&mut self, mp3_dir: &Path) -> Option<SynthSave>
    {
        // 重复 TTS_COMPLETE 和超时不能重复保存同一条。
        if !self.active || self.completed
        {
            return None;
        }
        self.completed = true;
        let saved = self.write_current(mp3_dir).unwrap_or_else(|error| SynthSave::Failed
        {
            index: self.index,
            error: error.to_string(),
        });
        Some(saved)
    }

    /// 清空队列和当前音频；最后成功路径仍可用于试听。
    pub(crate) fn cancel(&mut self)
    {
        self.queue = VecDeque::new();
        self.buffer = Ok(spooled_tempfile(SYNTH_MEMORY_BYTES));
        self.current_text = String::new();
        self.active = false;
        self.completed = false;
    }

    pub(crate) fn is_active(&self) -> bool
    {
        self.active
    }

    pub(crate) fn current_index(&self) -> usize
    {
        self.index
    }

    /// 返回当前条序号、文本和是否已完成，供专用状态标签显示。
    pub(crate) fn progress(&self) -> (usize, String, bool)
    {
        (self.current_index(), self.current_text.clone(), self.completed)
    }

    pub(crate) fn last_path(&self) -> Option<&Path>
    {
        self.last_path.as_deref()
    }

    /// 把本条已收集的音频写到 mp3_dir；成功返回路径及字节数，空音频不建文件，I/O 错误传给调用方。
    fn write_current(&mut self, mp3_dir: &Path) -> io::Result<SynthSave>
    {
        let mut audio = std::mem::replace(&mut self.buffer, Ok(spooled_tempfile(SYNTH_MEMORY_BYTES)))?; // 取走本条所有权，退出时释放，不保留上一条峰值。
        if audio.stream_position()? == 0 // 服务端无音频时保留上次可试听文件。
        {
            return Ok(SynthSave::Empty { index: self.index });
        }
        audio.rewind()?;
        let preferred = mp3_dir.join(format!("{}.mp3", sanitize_file_stem(&self.current_text))); // Python 文件首选名称。
        let (mut file, path) = crate::paths::create_output(&preferred)?; // 原子选择不冲突的最终名称。
        let bytes = io::copy(&mut audio, &mut file)?; // 直接从内存或临时文件复制，不构造整条音频副本。
        self.last_path = Some(path.clone());
        Ok(SynthSave::Saved { index: self.index, path, bytes })
    }
}

/// 将原生文本框的 text 整理成单条请求；Windows 的 CRLF 和 LF 都只产生一个中文逗号。
pub(crate) fn prepare_single(text: &str) -> VecDeque<String>
{
    let trimmed = text.trim(); // 与 Tk 文本框读取后执行 strip 的顺序一致。
    if trimmed.is_empty() // 纯空白不触发合成。
    {
        return VecDeque::new();
    }
    let mut single = String::with_capacity(trimmed.len()); // 直接写入一份结果，不为每行另建字符串。
    for part in trimmed.split_inclusive('\n')
    {
        if let Some(line) = part.strip_suffix('\n') // 遇到真实换行时，同时去掉可能存在的 CR。
        {
            single.push_str(line.strip_suffix('\r').unwrap_or(line));
            single.push('，');
        }
        else
        {
            single.push_str(part);
        }
    }
    VecDeque::from([single])
}

/// 按 Python splitlines 拆分批量 text，返回去首尾空白且不含空行的请求队列。
pub(crate) fn prepare_batch(text: &str) -> VecDeque<String>
{
    text.split(crate::TEXT_LINE_ENDS)
        .map(str::trim)
        .filter(|line| !line.is_empty())
        .map(str::to_owned)
        .collect()
}

/// 从第一个括号数字提取音色；无括号时采用完整输入，空输入回退小犀。
pub fn parse_voice_id(input: &str) -> String
{
    let trimmed = input.trim();
    if let Some(id) = parenthesized_digits(trimmed, false)
    {
        return id;
    }
    // 空白音色没有可发送值，回退默认小犀。
    if trimmed.is_empty()
    {
        return DEFAULT_VOICE_ID.to_string();
    }
    trimmed.to_string()
}

/// 从第一个括号内的一位数字提取情绪；非数字完整输入回退中立。
pub fn parse_emotion(input: &str) -> String
{
    let trimmed = input.trim();
    if let Some(emotion) = parenthesized_digits(trimmed, true)
    {
        return emotion;
    }
    // 与页面一致，只有完整数字串才直接作为情绪值。
    if trimmed.is_empty() || !trimmed.chars().all(|ch| ch.is_ascii_digit())
    {
        return DEFAULT_EMOTION.to_string();
    }
    trimmed.to_string()
}

fn parse_number<T>(text: &str, default: T, label: &str) -> Result<T, String>
where
    T: std::str::FromStr,
{
    let trimmed = text.trim();
    // 空数值使用页面默认值。
    if trimmed.is_empty()
    {
        return Ok(default);
    }
    trimmed.parse::<T>().map_err(|_| format!("{label}不是有效数字: {trimmed}"))
}

fn parenthesized_digits(input: &str, single_digit: bool) -> Option<String>
{
    for (start, _) in input.match_indices('(')
    {
        let value_start = start + 1;
        let rest = &input[value_start..];
        let Some(end) = rest.find(')') else {
            continue;
        };
        let value = &rest[..end];
        // 跳过不符合数字规则的括号，继续寻找下一组。
        if is_digit_value(value, single_digit)
        {
            return Some(value.to_string());
        }
    }
    None
}

fn is_digit_value(value: &str, single_digit: bool) -> bool
{
    let all_digits = !value.is_empty() && value.chars().all(|ch| ch.is_ascii_digit());
    let right_length = !single_digit || value.chars().count() == 1;
    all_digits && right_length
}

/// 将 text 转成 Python 版合成文件主名；只在最后一个点后识别 mp3 扩展名，不按字节截字符。
fn sanitize_file_stem(text: &str) -> String
{
    let cleaned: String = text.chars().map(replace_forbidden_char).collect(); // 每个文件名禁用字符用一个下划线代替。
    let name = cleaned.trim().trim_end_matches([' ', '.']); // 先按参照去首尾空白及尾部句点。
    if name.is_empty() // 没有可用字符时使用默认名；只有扩展名则保留空主名。
    {
        return "tts".into();
    }
    match name.rsplit_once('.')
    {
        Some((stem, extension)) if extension.eq_ignore_ascii_case("mp3") => stem.into(),
        _ => name.into(),
    }
}

fn replace_forbidden_char(ch: char) -> char
{
    // Windows 禁用字符和控制字符逐字替换，不折叠连续下划线。
    if "<>:\"/\\|?*".contains(ch) || ch <= '\u{1f}'
    {
        return '_';
    }
    ch
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::{AtomicU64, Ordering};

    static NEXT_TEST_DIR: AtomicU64 = AtomicU64::new(0);

    fn test_directory() -> PathBuf
    {
        let id = NEXT_TEST_DIR.fetch_add(1, Ordering::Relaxed);
        let path = std::env::temp_dir().join(format!("joytool_synth_test_{}_{}", std::process::id(), id));
        fs::create_dir_all(&path).expect("create test directory");
        path
    }

    #[test]
    fn file_names_match_cleaning_extension_and_conflicts()
    {
        let directory = test_directory();
        let preferred = directory.join(format!("{}.mp3", sanitize_file_stem("  你好:<世界>.MP3  ")));
        let (_, first) = crate::paths::create_output(&preferred).unwrap();
        assert_eq!(first.file_name().unwrap(), "你好__世界_.mp3");
        fs::write(&first, [1_u8]).expect("occupy first name");
        let (_, second) = crate::paths::create_output(&preferred).unwrap();
        assert_eq!(second.file_name().unwrap(), "你好__世界__2.mp3");
        assert_eq!(sanitize_file_stem("\n"), "_");
        assert_eq!(sanitize_file_stem(" . "), "tts");
        let _ = fs::remove_dir_all(directory);
    }

    #[test]
    fn synthesis_timeout_uses_latest_audio_and_finishes_once()
    {
        let directory = test_directory();
        let start = Instant::now();
        let mut state = SynthState::new();
        let request = state.start(prepare_single("hello"), SynthParams::default(), start).unwrap();
        assert_eq!(request.index, 1);
        assert!(!state.is_timed_out(start + SYNTH_IDLE_TIMEOUT));
        assert!(state.is_timed_out(start + SYNTH_IDLE_TIMEOUT + Duration::from_millis(1)));
        assert!(state.append_audio(&[1, 2, 3], start + SYNTH_IDLE_TIMEOUT));
        assert!(!state.is_timed_out(start + SYNTH_IDLE_TIMEOUT + Duration::from_millis(1)));
        let saved = state.finish_current(&directory);
        assert!(matches!(saved, Some(SynthSave::Saved { bytes: 3, .. })));
        assert!(state.finish_current(&directory).is_none());
        assert!(state.advance(start).is_none());
        assert!(!state.is_active());
        let _ = fs::remove_dir_all(directory);
    }

    #[test]
    fn batch_advances_after_empty_item_and_resets_after_last_item()
    {
        let directory = test_directory();
        let now = Instant::now();
        let mut state = SynthState::new();
        let first = state.start(prepare_batch("first\nsecond"), SynthParams::default(), now).unwrap();
        assert_eq!(first.text, "first");
        assert!(matches!(state.finish_current(&directory), Some(SynthSave::Empty { index: 1 })));
        let second = state.advance(now).unwrap();
        assert_eq!(second.text, "second");
        assert!(state.is_active());
        assert!(state.append_audio(&[4, 5, 6, 7], now));
        assert!(matches!(state.finish_current(&directory), Some(SynthSave::Saved { index: 2, .. })));
        assert!(state.advance(now).is_none());
        assert!(!state.is_active());
        let _ = fs::remove_dir_all(directory);
    }

    #[test]
    fn text_split_and_parameter_parsing_match_page_rules()
    {
        assert_eq!(prepare_single(" 一\n二 "), VecDeque::from(["一，二".to_string()]));
        assert_eq!(
            prepare_batch(" 一 \n\n 二\n"),
            VecDeque::from(["一".to_string(), "二".to_string()])
        );
        assert_eq!(parse_voice_id("小犀 (40228)"), "40228");
        assert_eq!(parse_voice_id(""), "40228");
        assert_eq!(parse_emotion("高兴 (1)"), "1");
        assert_eq!(parse_emotion("未知"), "0");
        let params = SynthParams::from_ui("16000", "", "", "小犀 (40228)", "0", "0").unwrap();
        assert_eq!(params.voice_speed, 1.0);
        assert_eq!(params.voice_volume, 5.0);
        assert_eq!(params.pitch, Some(0.0));
        let custom = SynthParams::from_ui("44100", "1.1", "7", "私人音色 (123456)", "", "8").unwrap(); // 手输不在候选表内的参数。
        assert_eq!((custom.sample_rate, custom.voice_id.as_str(), custom.emotion.as_deref(), custom.pitch), (44100, "123456", Some("8"), Some(0.0)));
        assert_eq!(SynthParams::from_ui("44100", "", "", "123456", "1.5", "8").unwrap().pitch, Some(1.5));
    }
    /// 以模拟返回字节走真实收尾路径，核对中文、emoji、大小写扩展名和空主名重名。
    #[test]
    fn unicode_output_names_follow_python_without_overwriting()
    {
        let directory = tempfile::tempdir().unwrap(); // 本用例独占输出，不读取真实音频。
        let now = Instant::now(); // 无须等待或启动任何线程。
        let mut state = SynthState::new(); // 保留连续多条结果以覆盖文件编号规则。
        for (text, expected) in [
            ("你好",      "你好.mp3"),
            ("🎵你",      "🎵你.mp3"),
            ("你好.Mp3",  "你好_2.mp3"),
            ("你好",      "你好_3.mp3"),
            (".mp3",      ".mp3"),
            (".MP3",      "_2.mp3"),
        ]
        {
            state.start(prepare_single(text), SynthParams::default(), now).unwrap();
            assert!(state.append_audio(text.as_bytes(), now));
            let Some(SynthSave::Saved { path, bytes, .. }) = state.finish_current(directory.path()) else { panic!("保存失败：{text}"); };
            assert_eq!(path.file_name().unwrap(), expected);
            assert_eq!(bytes, text.len() as u64);
            assert_eq!(fs::read(path).unwrap(), text.as_bytes());
            assert!(state.advance(now).is_none());
        }
    }

    /// Windows 文本框使用 CRLF，Python 批量 splitlines 也接受单独 CR 和 Unicode 行分隔符。
    #[test]
    fn native_multiline_text_matches_python_input_rules()
    {
        assert_eq!(prepare_single(" 第一行\r\n\r\n第二行 "), ["第一行，，第二行"]);
        let text = " 一\r二\n三\r\n四\u{b}五\u{c}六\u{1c}七\u{1d}八\u{1e}九\u{85}十\u{2028}十一\u{2029}十二 ";
        assert_eq!(prepare_batch(text), ["一", "二", "三", "四", "五", "六", "七", "八", "九", "十", "十一", "十二"]);
    }

    /// 验证跨阈值仍逐字节保存，取消和磁盘错误均不覆盖最后一次成功的结果。
    #[test]
    fn long_synthesis_spills_to_disk_and_releases_buffer_on_each_exit()
    {
        let directory = tempfile::tempdir().unwrap(); // 本次离线保存目录。
        let now = Instant::now(); // 帧时间固定，不依赖网络或播放。
        let chunk = [0x37; 4096]; // 固定首段，跨阈值用不同的末字节验证边界。
        let mut state = SynthState::new(); // 共享同一实例，检查下一条不继承前一条的数据。
        state.start(prepare_batch("长音频\n失败条目\n取消条目"), SynthParams::default(), now).unwrap();
        for _ in 0..SYNTH_MEMORY_BYTES / chunk.len()
        {
            assert!(state.append_audio(&chunk, now));
        }
        assert!(!state.buffer.as_ref().unwrap().is_rolled());
        assert!(state.append_audio(&[0x99], now));
        assert!(state.buffer.as_ref().unwrap().is_rolled());
        let Some(SynthSave::Saved { path, bytes, .. }) = state.finish_current(directory.path()) else { panic!("未保存完整音频"); };
        assert_eq!(bytes, SYNTH_MEMORY_BYTES as u64 + 1);
        let saved = fs::read(&path).unwrap(); // 检查长度和逐段内容，不能只看成功状态。
        assert_eq!(saved.len(), SYNTH_MEMORY_BYTES + 1);
        assert!(saved[..SYNTH_MEMORY_BYTES].iter().all(|&byte| byte == 0x37));
        assert_eq!(saved[SYNTH_MEMORY_BYTES], 0x99);
        assert!(!state.buffer.as_ref().unwrap().is_rolled());
        state.advance(now).unwrap();
        state.buffer = Ok(tempfile::spooled_tempfile_in(0, directory.path().join("不存在")));
        assert!(state.append_audio(&chunk, now));
        assert!(matches!(state.finish_current(directory.path()), Some(SynthSave::Failed { index: 2, .. })));
        assert_eq!(state.last_path(), Some(path.as_path()));
        state.advance(now).unwrap();
        assert!(state.append_audio(&chunk, now));
        state.buffer.as_mut().unwrap().roll().unwrap();
        state.cancel();
        assert!(!state.buffer.as_ref().unwrap().is_rolled());
        assert_eq!(state.last_path(), Some(path.as_path()));
        assert_eq!(fs::read_dir(directory.path()).unwrap().count(), 1);
    }

}
