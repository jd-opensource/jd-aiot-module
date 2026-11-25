use std::collections::BTreeMap;
use std::fs;
use std::io::{self, BufWriter, Write};
use std::path::Path;

use serde::{Deserialize, Serialize};
use serde_json::Value;

/// credentials.json 的顶层结构。
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(default)]
pub struct Config {
    pub joyinside: Credentials,
}

impl Default for Config {
    fn default() -> Self {
        Self {
            joyinside: Credentials::default(),
        }
    }
}

/// JOYINSIDE 凭据；字段名与 Python credentials.json 完全一致。
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(default)]
pub struct Credentials {
    #[serde(rename = "accessKeyID", deserialize_with = "entry_text")]
    pub access_key_id: String,
    #[serde(rename = "accessKeySecret", deserialize_with = "entry_text")]
    pub access_key_secret: String,
    #[serde(rename = "appId", deserialize_with = "entry_text")]
    pub app_id: String,
    #[serde(rename = "vendorId", deserialize_with = "entry_text")]
    pub vendor_id: String,
    #[serde(deserialize_with = "entry_text")]
    pub sn: String,
    #[serde(rename = "botId", deserialize_with = "entry_text")]
    pub bot_id: String,
    #[serde(rename = "deviceToken", deserialize_with = "entry_text")]
    pub device_token: String,
    #[serde(flatten)]
    pub extra: BTreeMap<String, Value>,
}

/// 将 deserializer 读到的单个凭据值转为输入框文本。数字 ID 不影响其他字段，空值和非标量不作可用凭据。
fn entry_text<'de, D: serde::Deserializer<'de>>(deserializer: D) -> Result<String, D::Error>
{
    match Value::deserialize(deserializer)?
    {
        Value::String(text) => Ok(text),
        Value::Number(number) => Ok(number.to_string()),
        Value::Bool(true) => Ok("True".into()),
        Value::Bool(false) => Ok("False".into()),
        Value::Null | Value::Array(_) | Value::Object(_) => Ok(String::new()),
    }
}

impl Default for Credentials {
    fn default() -> Self {
        Self {
            access_key_id: "bfffdef5c2ea4f05aa175cfd".into(),
            access_key_secret: "a509b775092643eab6a4fb7a791214a7".into(),
            app_id: "11669".into(),
            vendor_id: "100294".into(),
            sn: "010203040506".into(),
            bot_id: String::new(),
            device_token: String::new(),
            extra: BTreeMap::new(),
        }
    }
}

/// 从调用方指定路径读取凭据；文件不存在、读取失败或 JSON 非法时返回默认值。
pub fn load_config(path: impl AsRef<Path>) -> Config {
    let text = match fs::read_to_string(path) {
        Ok(text) => text,
        Err(_) => return Config::default(),
    };
    serde_json::from_str(&text).unwrap_or_default()
}

/// 将 config 写入 path 同目录的临时文件，写完后一次替换；成功返回 Ok，失败保留原文件并返回 I/O 错误。
pub fn save_config(path: impl AsRef<Path>, config: &Config) -> io::Result<()>
{
    let path = path.as_ref(); // 保存与重载共用调用方指定的位置。
    let directory = path.parent().filter(|part| !part.as_os_str().is_empty()).unwrap_or(Path::new(".")); // 改名不跨卷。
    #[cfg(windows)]
    let mut pending = tempfile::Builder::new().make_in(directory, |name| fs::File::create_new(name))?; // 正常文件属性，替换后不遗留临时文件属性。
    #[cfg(not(windows))]
    let mut pending = tempfile::NamedTempFile::new_in(directory)?; // 采用 tempfile 的私有文件权限。
    {
        let mut writer = BufWriter::new(pending.as_file_mut()); // 合并 JSON 写入，保留两格缩进及 UTF-8 文本。
        serde_json::to_writer_pretty(&mut writer, config)?;
        writer.flush()?;
    }
    let pending = pending.into_temp_path(); // 关闭写句柄，路径仍由 tempfile 管理，出错自动清理。
    #[cfg(windows)]
    {
        use std::os::windows::ffi::OsStrExt;
        use windows_sys::Win32::Storage::FileSystem::ReplaceFileW;
        let target: Vec<u16> = path.as_os_str().encode_wide().chain(Some(0)).collect(); // 已存在的配置文件。
        let replacement: Vec<u16> = pending.as_os_str().encode_wide().chain(Some(0)).collect(); // 写完的同目录文件。
        // ReplaceFileW 保留旧文件的访问控制，并允许使用共享删除标志的旧读者继续读自己的快照。
        let replaced = unsafe
        {
            ReplaceFileW(
                target.as_ptr(),
                replacement.as_ptr(),
                std::ptr::null(),
                0,
                std::ptr::null(),
                std::ptr::null(),
            )
        };
        if replaced != 0 // 已有目标已替换，无需再次改名。
        {
            return Ok(());
        }
        let error = io::Error::last_os_error(); // 只在首次保存、目标尚不存在时改走创建路径。
        if error.kind() != io::ErrorKind::NotFound // 共享限制或权限错误直接报告，不截断或删除原文件。
        {
            return Err(error);
        }
    }
    pending.persist(path).map_err(|failure| failure.error)
}
