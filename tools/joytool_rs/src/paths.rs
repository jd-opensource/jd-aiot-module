/* ========================== paths 框架卡 ==========================
 * 职责：定位 exe 旁的数据文件，并在 commands.json 缺失时写入内嵌默认内容。
 *
 *   来源（入口 3）             关键链路（本模块）                         去向（出口 2）
 * ① JOYTOOL_HOME ─► app_dir ─► AppPaths::discover ─► root ─► 六个数据路径
 * ② current_exe ───► app_dir ─► AppPaths::discover ─► root ─► 六个数据路径
 * ③ 调用方根目录 ──► AppPaths::from_root ─► ensure_commands ─[文件缺失]─► commands.json
 *
 * [前置条件] JOYTOOL_HOME 非空时优先；写入只创建新文件，不覆盖已有命令表。
 * 时序：定位根目录 → 取文件路径 → 缺失时写入默认命令 → 按 UTF-8 读回。
 * 文件职责：paths.rs 路径与内置资源 | settings.rs 设置 | theme.rs 配色。
 * ================================================================== */

use std::env;
use std::ffi::{OsStr, OsString};
use std::fs;
use std::io::{self, Write};
use std::path::{Path, PathBuf};

pub const JOYTOOL_HOME: &str = "JOYTOOL_HOME";
pub const DEFAULT_COMMANDS_JSON: &str = include_str!("../../joytool/commands.json");

#[derive(Clone, Debug, Eq, PartialEq)]
pub struct AppPaths
{
    root: PathBuf,
}

/// 读取测试覆盖目录；空值表示不覆盖，返回调用方可直接使用的目录。
fn home_override(value: Option<OsString>) -> Option<PathBuf>
{
    // 业务条件：环境变量缺失或内容为空时使用 exe 旁目录。
    if value.as_ref().is_none_or(|value| value.is_empty())
    {
        return None;
    }
    value.map(PathBuf::from)
}

/// 从 exe 完整路径取所在目录；没有父目录时返回错误。
fn executable_app_dir(executable: &Path) -> io::Result<PathBuf>
{
    // 业务条件：current_exe 必须位于某个目录，不能把空路径当数据目录。
    if executable.parent().is_none()
    {
        return Err(io::Error::new(
            io::ErrorKind::NotFound,
            "无法确定程序所在目录",
        ));
    }
    Ok(executable.parent().expect("父目录已检查").to_path_buf())
}

/** @brief 返回数据根目录，JOYTOOL_HOME 非空时优先，否则取当前 exe 旁目录。
 *  @return 成功为目录；读取 exe 路径失败或无父目录时为错误。
 */
pub fn app_dir() -> io::Result<PathBuf>
{
    // 业务条件：测试覆盖存在时不查询 exe，避免测试依赖实际安装位置。
    if let Some(root) = home_override(env::var_os(JOYTOOL_HOME))
    {
        return Ok(root);
    }
    executable_app_dir(&env::current_exe()?)
}

impl AppPaths
{
    /** @brief 按环境变量或 exe 位置建立路径集合。
     *  @return 成功为路径集合；定位 exe 失败时为错误。
     */
    pub fn discover() -> io::Result<Self>
    {
        Ok(Self::from_root(app_dir()?))
    }

    /** @brief 从指定根目录建立路径集合。
     *  @param root 数据文件所在目录。
     *  @return 不读写磁盘的路径集合。
     */
    pub fn from_root(root: impl Into<PathBuf>) -> Self
    {
        Self { root: root.into() }
    }

    /** @brief 返回数据根目录。 */
    pub fn root(&self) -> &Path
    {
        &self.root
    }

    /** @brief 返回串口与 MCU 日志目录路径。 */
    pub fn logs_dir(&self) -> PathBuf
    {
        self.root.join("logs")
    }

    /** @brief 返回录音 WAV 目录路径。 */
    pub fn wav_dir(&self) -> PathBuf
    {
        self.root.join("wav")
    }

    /** @brief 返回可编辑命令表路径。 */
    pub fn commands_path(&self) -> PathBuf
    {
        self.root.join("commands.json")
    }

    /** @brief 返回界面设置文件路径。 */
    pub fn settings_path(&self) -> PathBuf
    {
        self.root.join("settings.json")
    }

    /** @brief 返回 JOYINSIDE 凭据文件路径。 */
    pub fn credentials_path(&self) -> PathBuf
    {
        self.root.join("credentials.json")
    }

    /** @brief 返回产测配置文件路径。 */
    pub fn factory_config_path(&self) -> PathBuf
    {
        self.root.join("factory_config.json")
    }

    /** @brief 确保命令表存在，缺失时写入编译期内嵌的默认 JSON。
     *  @return 成功为命令表路径；建目录或写文件失败时为错误。
     */
    pub fn ensure_commands(&self) -> io::Result<PathBuf>
    {
        let path = self.commands_path();
        if !path.is_file() // 已有命令表不重写；另一个实例可能同时第一次启动。
        {
            fs::create_dir_all(&self.root)?;
            write_config(&path, DEFAULT_COMMANDS_JSON.as_bytes(), false)?;
        }
        Ok(path)
    }

}

/// 在 path 同目录写完 bytes 后替换配置；replace 为 false 时保留已经存在的文件。
/// 成功返回 Ok，创建、写入或替换失败时保留原文件并返回 I/O 错误。
pub fn write_config(path: &Path, bytes: &[u8], replace: bool) -> io::Result<()>
{
    let directory = path.parent().filter(|p| !p.as_os_str().is_empty()).unwrap_or(Path::new(".")); // 同目录改名，不跨卷。
    let mut temporary = tempfile::NamedTempFile::new_in(directory)?; // 并发写者各自写临时文件。
    temporary.write_all(bytes)?;
    let published = if replace // 用户主动保存时替换旧版本；初始化时绝不覆盖用户数据。
    {
        temporary.persist(path)
    }
    else
    {
        temporary.persist_noclobber(path)
    };
    match published
    {
        Ok(_) => Ok(()),
        Err(error) if !replace && error.error.kind() == io::ErrorKind::AlreadyExists => Ok(()),
        Err(error) => Err(error.error),
    }
}

/// 按 preferred 首选路径新建输出文件；同名时从 _2 顺延，返回独占创建的文件和实际路径。
/// 只在系统明确返回已存在时换名，不截断其他窗口的文件，也不掩盖磁盘或权限错误。
pub fn create_output(preferred: &Path) -> io::Result<(fs::File, PathBuf)>
{
    let parent = preferred.parent().ok_or_else(|| io::Error::other("输出路径缺少目录"))?; // 输出目录。
    let stem = preferred.file_stem().ok_or_else(|| io::Error::other("输出路径缺少文件名"))?; // 不含扩展名的原名。
    let (stem, extension) = match (preferred.extension(), stem.to_str().and_then(|s| s.strip_prefix('.')))
    {
        // 如 .mp3：首个路径不变，重名时给空主名加序号，得到 _2.mp3。
        (None, Some(extension)) => (OsStr::new(""), Some(OsStr::new(extension))),
        (extension, _) => (stem, extension),
    };
    fs::create_dir_all(parent)?;
    for index in 1..=u64::MAX
    {
        let path = if index == 1 // 第一份保持与 Python 相同的文件名。
        {
            preferred.to_owned()
        }
        else
        {
            let mut name = stem.to_owned(); // 只修改文件名，不改变目录及非 ASCII 字符。
            name.push(format!("_{index}"));
            if let Some(ext) = extension // 无扩展名时不额外写入句点。
            {
                name.push(".");
                name.push(ext);
            }
            parent.join(name)
        };
        match fs::File::create_new(&path)
        {
            Ok(file) => return Ok((file, path)),
            Err(error) if error.kind() == io::ErrorKind::AlreadyExists => continue,
            Err(error) => return Err(error),
        }
    }
    Err(io::Error::other("输出文件序号已用尽"))
}

#[cfg(test)]
mod tests
{
    use super::*;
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
            let path = env::temp_dir().join(format!(
                "joytool-paths-{}-{stamp}-{id}",
                std::process::id()
            ));
            fs::create_dir_all(&path).expect("应能建立测试目录");
            Self { path }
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
    fn home_override_accepts_only_nonempty_values()
    {
        assert_eq!(home_override(None), None);
        assert_eq!(home_override(Some(OsString::new())), None);
        assert_eq!(
            home_override(Some(OsString::from("D:\\test-home"))),
            Some(PathBuf::from("D:\\test-home"))
        );
    }

    #[test]
    fn app_paths_cover_every_data_file()
    {
        let paths = AppPaths::from_root("D:\\tool-home");
        assert_eq!(paths.logs_dir(), PathBuf::from("D:\\tool-home\\logs"));
        assert_eq!(paths.wav_dir(), PathBuf::from("D:\\tool-home\\wav"));
        assert_eq!(paths.commands_path(), PathBuf::from("D:\\tool-home\\commands.json"));
        assert_eq!(paths.settings_path(), PathBuf::from("D:\\tool-home\\settings.json"));
        assert_eq!(paths.credentials_path(), PathBuf::from("D:\\tool-home\\credentials.json"));
        assert_eq!(
            paths.factory_config_path(),
            PathBuf::from("D:\\tool-home\\factory_config.json")
        );
    }

    #[test]
    fn executable_app_dir_uses_parent()
    {
        let exe = PathBuf::from("D:\\dist\\JOYTOOL.exe");
        assert_eq!(executable_app_dir(&exe).expect("应有父目录"), PathBuf::from("D:\\dist"));
    }

    #[test]
    fn ensure_commands_seeds_once_and_preserves_edits()
    {
        let dir = TestDir::new();
        let paths = AppPaths::from_root(&dir.path);
        paths.ensure_commands().expect("应创建默认命令文件");
        assert_eq!(fs::read_to_string(paths.commands_path()).expect("应写入默认命令"), DEFAULT_COMMANDS_JSON);
        fs::write(paths.commands_path(), "[]\n").expect("应能模拟用户编辑");
        paths.ensure_commands().expect("重复初始化不应覆盖用户文件");
        assert_eq!(fs::read_to_string(paths.commands_path()).expect("应读取用户命令"), "[]\n");
    }
    /// 多个写者同时使用相同首选名称时，每份数据都能完整读回。
    #[test]
    fn concurrent_outputs_never_overwrite_each_other()
    {
        let directory = TestDir::new(); // 本测试独立输出目录。
        let preferred = directory.path.join("测.log"); // 模拟多个窗口在同一秒开启记录。
        std::thread::scope(|scope|
        {
            let handles: Vec<_> = (0u8..8).map(|index|
            {
                let path = &preferred; // 各线程刻意使用同一个路径。
                scope.spawn(move ||
                {
                    let (mut file, actual) = create_output(path).unwrap(); // 已原子创建的文件及实际序号。
                    file.write_all(&[index]).unwrap();
                    (actual, index)
                })
            }).collect();
            for handle in handles
            {
                let (path, index) = handle.join().unwrap(); // 检查各输出没有被后来者覆盖。
                assert_eq!(fs::read(path).unwrap(), [index]);
            }
        });
        assert!(directory.path.join("测_8.log").is_file());
    }

}
