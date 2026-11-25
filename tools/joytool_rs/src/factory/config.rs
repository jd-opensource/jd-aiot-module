/* ========================== 产测配置框架卡 ==========================
 * 职责：按调用方给出的路径读写 factory JSON，不决定应用目录。
 *
 *   来源（入口 2）                  关键链路（本模块）                  去向（出口 2）
 * ① path ──► FactoryConfig::load ─► 读取/解析失败用默认值 ─► WiFi 参数
 * ② path + 参数 ─► FactoryConfig::save ─► SSID 去首尾空白 ─► JSON 文件
 *
 * [前置条件] 密码保留原值；文件路径由 root 提供
 * 时序：路径 → 读取或组 JSON → 配置对象或文件
 * ================================================================== */

use serde::{Deserialize, Serialize};
use std::fs;
use std::io;
use std::path::Path;

/// 文件中保存的产测参数；字段名与 Python 配置一致。
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct FactoryConfig
{
    pub wifi_ssid: String,
    pub wifi_password: String,
}

impl FactoryConfig
{
    /// 从 path 读取配置；读取或解析失败时返回两个空字符串。
    pub fn load(path: &Path) -> Self
    {
        let Ok(bytes) = fs::read(path) else
        {
            return Self::default();
        };
        serde_json::from_slice(&bytes).unwrap_or_default()
    }

    /// 把参数写入 path；SSID 去首尾空白，密码原样保存，返回文件错误。
    pub fn save(path: &Path, ssid: &str, password: &str) -> io::Result<()>
    {
        let config = Self {
            wifi_ssid: ssid.trim().to_owned(),
            wifi_password: password.to_owned(),
        };
        let bytes = serde_json::to_vec_pretty(&config)
            .map_err(|error| io::Error::new(io::ErrorKind::Other, error))?;
        crate::paths::write_config(path, &bytes, true)
    }
}

#[cfg(test)]
mod tests
{
    use super::*;
    use std::time::{SystemTime, UNIX_EPOCH};

    /// 构造当前测试专用路径；name 用于区分并行用例，返回临时文件路径。
    fn test_path(name: &str) -> std::path::PathBuf
    {
        let nonce = SystemTime::now().duration_since(UNIX_EPOCH).unwrap().as_nanos();
        std::env::current_dir().unwrap().join("target").join(format!(
            "joytool_factory_{name}_{}_{}.json",
            std::process::id(),
            nonce,
        ))
    }

    #[test]
    fn missing_and_invalid_files_use_empty_config()
    {
        let path = test_path("invalid");
        assert_eq!(FactoryConfig::load(&path), FactoryConfig::default());
        fs::write(&path, b"not json").unwrap();
        assert_eq!(FactoryConfig::load(&path), FactoryConfig::default());
        let _ = fs::remove_file(path);
    }

    #[test]
    fn save_trims_only_ssid_and_round_trips_password()
    {
        let path = test_path("round_trip");
        FactoryConfig::save(&path, "  test-ssid  ", "  secret  ").unwrap();
        let config = FactoryConfig::load(&path);
        assert_eq!(config.wifi_ssid, "test-ssid");
        assert_eq!(config.wifi_password, "  secret  ");
        let _ = fs::remove_file(path);
    }
}
