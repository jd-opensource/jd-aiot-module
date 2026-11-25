/* ========================== settings 框架卡 ==========================
 * 职责：读写 settings.json 中的主题名与日志容量，坏内容回默认值。
 *
 *   来源（入口 3）             关键链路（本模块）                         去向（出口 2）
 * ① settings.json ─► Settings::load ─► parse_settings ─► 字段检查 ─► Settings
 * ② 调用方主题名 ──► set_theme ─► theme::resolve_palette ─► 合法主题名
 * ③ 调用方容量 ────► set_log_capacity ─► 范围夹取 ─► Settings::save ─► settings.json
 *
 * [前置条件] 文件必须是 UTF-8 JSON 对象；容量只接受 1000..=1000000 的整数。
 * 时序：读取文件 → 逐项取有效值 → 旧格式补默认容量 → 界面使用。
 * 文件职责：settings.rs 设置字段与 JSON | paths.rs 文件位置 | theme.rs 主题名校验。
 * ================================================================== */

use serde::Serialize;
use serde_json::Value;
use std::fs;
use std::io;
use std::path::Path;

use crate::theme::{self, DEFAULT_PALETTE};

pub const DEFAULT_LOG_CAPACITY: usize = 100_000;
pub const MIN_LOG_CAPACITY: usize = 1_000;
pub const MAX_LOG_CAPACITY: usize = 1_000_000;

#[derive(Clone, Debug, Eq, PartialEq, Serialize)]
pub struct Settings
{
    theme: String,
    log_capacity: usize,
}

/// 判断文件中的容量是否属于允许范围，超出范围时使用默认值。
fn is_valid_capacity(value: u64) -> bool
{
    (MIN_LOG_CAPACITY as u64..=MAX_LOG_CAPACITY as u64).contains(&value)
}

/// 从 JSON 文本提取有效字段；文本或顶层结构无效时返回完整默认设置。
fn parse_settings(text: &str) -> Settings
{
    let value = serde_json::from_str::<Value>(text).unwrap_or(Value::Null);
    let object = value.as_object();
    let mut settings = Settings::default();

    // 业务条件：裸数组、字符串、空 JSON 等都不是设置对象，整份按坏文件处理。
    if object.is_none()
    {
        return settings;
    }
    let object = object.expect("对象已检查");

    // 业务条件：主题缺失、空串或类型不对时保留默认主题。
    if let Some(name) = object.get("theme").and_then(Value::as_str)
    {
        if !name.is_empty()
        {
            settings.set_theme(name);
        }
    }

    // 业务条件：容量缺失、非整数或越界时保留默认容量，兼容只有 theme 的旧文件。
    if let Some(capacity) = object.get("log_capacity").and_then(Value::as_u64)
    {
        if is_valid_capacity(capacity)
        {
            settings.log_capacity = capacity as usize;
        }
    }
    settings
}

impl Default for Settings
{
    /// 返回石墨主题与默认日志容量。
    fn default() -> Self
    {
        Self {
            theme: DEFAULT_PALETTE.to_owned(),
            log_capacity: DEFAULT_LOG_CAPACITY,
        }
    }
}

impl Settings
{
    /** @brief 从文件读取设置，任何读文件或 JSON 错误都返回默认值。
     *  @param path settings.json 路径。
     *  @return 字段已校验的设置，不产生错误值。
     */
    pub fn load(path: impl AsRef<Path>) -> Self
    {
        // 业务条件：文件不存在或无法按 UTF-8 读取时，与 Python 版一样回默认主题。
        if let Ok(text) = fs::read_to_string(path)
        {
            return parse_settings(&text);
        }
        Self::default()
    }

    /** @brief 把当前设置以缩进 JSON 写入文件。
     *  @param path settings.json 路径。
     *  @return 写盘成功或序列化、写入错误。
     */
    pub fn save(&self, path: impl AsRef<Path>) -> io::Result<()>
    {
        let text = serde_json::to_vec_pretty(self)
            .map_err(|error| io::Error::new(io::ErrorKind::InvalidData, error))?;
        crate::paths::write_config(path.as_ref(), &text, true)
    }

    /** @brief 返回已解析的合法主题名。 */
    pub fn theme(&self) -> &str
    {
        &self.theme
    }

    /** @brief 返回当前日志容量，单位为可保留的日志行数。 */
    pub fn log_capacity(&self) -> usize
    {
        self.log_capacity
    }

    /** @brief 解析并设置主题，兼容 dark/light 别名，非法名字回默认主题。
     *  @param name 主题名或旧版别名。
     */
    pub fn set_theme(&mut self, name: &str)
    {
        self.theme = theme::resolve_palette(name).name.to_owned();
    }

    #[allow(dead_code)]
    /** @brief 设置日志容量，超出范围的值夹到最近边界。
     *  @param capacity 希望保留的日志行数。
     */
    pub fn set_log_capacity(&mut self, capacity: usize)
    {
        self.log_capacity = capacity.clamp(MIN_LOG_CAPACITY, MAX_LOG_CAPACITY);
    }
}

#[cfg(test)]
mod tests
{
    use super::*;
    use std::path::PathBuf;
    use std::sync::atomic::{AtomicU64, Ordering};
    use std::time::{SystemTime, UNIX_EPOCH};

    static NEXT_DIR_ID: AtomicU64 = AtomicU64::new(0);

    struct TestDir
    {
        path: PathBuf,
    }

    impl TestDir
    {
        /// 建立本次测试专用目录，返回自动清理的目录对象。
        fn new() -> Self
        {
            let stamp = SystemTime::now()
                .duration_since(UNIX_EPOCH)
                .expect("系统时间应晚于 Unix 纪元")
                .as_nanos();
            let id = NEXT_DIR_ID.fetch_add(1, Ordering::Relaxed);
            let path = std::env::temp_dir().join(format!(
                "joytool-settings-{}-{stamp}-{id}",
                std::process::id()
            ));
            fs::create_dir_all(&path).expect("应能建立测试目录");
            Self { path }
        }

        /// 返回目录中的设置文件路径。
        fn settings_path(&self) -> PathBuf
        {
            self.path.join("settings.json")
        }
    }

    impl Drop for TestDir
    {
        /// 删除测试目录及文件；清理失败不掩盖原测试结果。
        fn drop(&mut self)
        {
            let _ = fs::remove_dir_all(&self.path);
        }
    }

    #[test]
    fn missing_and_bad_files_use_defaults()
    {
        let dir = TestDir::new();
        let path = dir.settings_path();
        assert_eq!(Settings::load(&path), Settings::default());
        fs::write(&path, "not json").expect("应写入坏文件");
        assert_eq!(Settings::load(&path), Settings::default());
        fs::write(&path, "[]").expect("应写入非对象 JSON");
        assert_eq!(Settings::load(&path), Settings::default());
    }

    #[test]
    fn legacy_theme_file_gets_default_capacity()
    {
        let dir = TestDir::new();
        let path = dir.settings_path();
        fs::write(&path, r#"{"theme":"dark"}"#).expect("应写入旧设置");
        let settings = Settings::load(&path);
        assert_eq!(settings.theme(), "graphite");
        assert_eq!(settings.log_capacity(), DEFAULT_LOG_CAPACITY);
    }

    #[test]
    fn valid_fields_survive_other_invalid_fields()
    {
        let dir = TestDir::new();
        let path = dir.settings_path();
        fs::write(&path, r#"{"theme":"paper","log_capacity":2}"#)
            .expect("应写入越界设置");
        let settings = Settings::load(&path);
        assert_eq!(settings.theme(), "paper");
        assert_eq!(settings.log_capacity(), DEFAULT_LOG_CAPACITY);
    }

    #[test]
    fn save_and_load_round_trip()
    {
        let dir = TestDir::new();
        let path = dir.settings_path();
        let mut settings = Settings::default();
        settings.set_theme("mist");
        settings.set_log_capacity(250_000);
        settings.save(&path).expect("应保存设置");
        assert_eq!(Settings::load(&path), settings);
        let text = fs::read_to_string(path).expect("应读回 JSON");
        assert!(text.contains("\"theme\": \"mist\""));
        assert!(text.contains("\"log_capacity\": 250000"));
    }

    #[test]
    fn setters_resolve_aliases_and_clamp_capacity()
    {
        let mut settings = Settings::default();
        settings.set_theme("light");
        settings.set_log_capacity(1);
        assert_eq!(settings.theme(), "ivory");
        assert_eq!(settings.log_capacity(), MIN_LOG_CAPACITY);
        settings.set_theme("unknown");
        settings.set_log_capacity(usize::MAX);
        assert_eq!(settings.theme(), DEFAULT_PALETTE);
        assert_eq!(settings.log_capacity(), MAX_LOG_CAPACITY);
    }
}
