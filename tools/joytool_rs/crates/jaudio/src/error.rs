use std::fmt;
use std::io;
use std::path::PathBuf;

/// jaudio 的统一返回类型，成功时返回 `T`，失败时返回具体错误。
pub type Result<T> = std::result::Result<T, AudioError>;

/// 音频解析、WAV 和单文件映射可能返回的错误。
#[derive(Debug)]
pub enum AudioError
{
    InvalidRpcmLength
    {
        actual: usize,
    },
    InvalidRpcmMagic,
    InvalidPcmLength,
    InvalidStats(String),
    InvalidWav(String),
    InvalidHttpPath(String),
    InvalidHttpFile(PathBuf),
    Io(io::Error),
    Wav(hound::Error),
}

impl fmt::Display for AudioError
{
    /// 把错误转换成可直接展示的中文说明；`f` 是格式化输出目标，返回格式化结果。
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result
    {
        match self
        {
            Self::InvalidRpcmLength
            {
                actual,
            } => write!(f, "RPCM 长度错误：{actual}，应为 {}", crate::rpcm::RPCM_PACKET_BYTES),
            Self::InvalidRpcmMagic => write!(f, "RPCM 头错误：应为 RPCM"),
            Self::InvalidPcmLength => write!(f, "PCM 为空或采样组不完整"),
            Self::InvalidStats(message) => f.write_str(message),
            Self::InvalidWav(message) => f.write_str(message),
            Self::InvalidHttpPath(path) => write!(f, "HTTP 路径不安全：{path}"),
            Self::InvalidHttpFile(path) => write!(f, "HTTP 映射不是普通文件：{}", path.display()),
            Self::Io(error) => error.fmt(f),
            Self::Wav(error) => error.fmt(f),
        }
    }
}

impl std::error::Error for AudioError
{
    /// 返回底层 I/O 或 WAV 错误；没有底层错误时返回 `None`。
    fn source(&self) -> Option<&(dyn std::error::Error + 'static)>
    {
        match self
        {
            Self::Io(error) => Some(error),
            Self::Wav(error) => Some(error),
            _ => None,
        }
    }
}

impl From<io::Error> for AudioError
{
    /// 保留标准 I/O 错误；`error` 是原始错误，返回统一错误枚举。
    fn from(error: io::Error) -> Self
    {
        Self::Io(error)
    }
}

impl From<hound::Error> for AudioError
{
    /// 保留 hound 的格式或读写错误；`error` 是原始错误，返回统一错误枚举。
    fn from(error: hound::Error) -> Self
    {
        Self::Wav(error)
    }
}
