/* ========================== 串口日志框架卡 ==========================
 * 职责：文本日志加毫秒时间戳写文件，并按 Python 参照滚动备份。
 *
 * 来源（入口 2）          关键链路（本模块）                    去向（出口 2）
 * ① 设备文本行 ─► append_line ─► strip_ansi/parse_level ─► File/调用方等级
 * ② 工具提示行 ─► append_line ─[monitor=true]─► ">>> " 前缀 ─► File
 *
 * [前置条件] 文件写入独占在串口 worker；每行先写文件再发 UI 事件
 * 时序：追加 → 超过 20MiB → .9 改名 .10 → 当前文件改名 .1 → 新建当前文件
 * ================================================================== */

use chrono::{DateTime, Local};
use std::fs::{self, File, OpenOptions};
use std::io::{self, Write};
use std::path::{Path, PathBuf};
use std::os::windows::fs::OpenOptionsExt;
use winapi::um::winnt::DELETE;

pub const LOG_MAX_BYTES: u64 = 20 * 1024 * 1024;
pub const LOG_BACKUP_COUNT: usize = 10;

/// 当前日志文件；只有串口 worker 写入，避免滚动时多个写者抢文件。
pub struct RotatingLog
{
    path: PathBuf,
    file: File,
    len: u64,
    max_bytes: u64,
    backups: usize,
    rotate_to: Option<usize>, // 中断时下一步的目标编号；0 表示只差新建当前日志。
}

/// 生成 HH:MM:SS.mmm；time 为本地时间，返回值可直接放入方括号。
pub fn format_timestamp(time: DateTime<Local>) -> String
{
    time.format("%H:%M:%S%.3f").to_string()
}

/// 去掉 ESP 日志颜色；text 为一行 UTF-8 文本，返回不含 ANSI 颜色序列的文本。
pub fn strip_ansi(text: &str) -> String
{
    let mut result = String::with_capacity(text.len()); // 只删除完整 SGR，普通文本整段复制。
    let mut remaining = text; // 尚未处理的 UTF-8 切片。
    while let Some(start) = remaining.find("\x1b[")
    {
        result.push_str(&remaining[..start]);
        let suffix = &remaining[start + 2..]; // ESC[ 之后只允许数字、分号及结尾 m。
        let digits = suffix.bytes().take_while(|byte| byte.is_ascii_digit() || *byte == b';').count();
        if suffix.as_bytes().get(digits) == Some(&b'm') // 合法的 SGR 序列不显示。
        {
            remaining = &suffix[digits + 1..];
        }
        else
        {
            result.push_str("\x1b[");
            remaining = suffix;
        }
    }
    result.push_str(remaining);
    result
}

/// 解析日志等级；line 为设备文本行，返回 V/D/I/W/E 或 RAW。
pub fn parse_level(line: &str) -> &'static str
{
    let bytes = line.as_bytes();
    if is_joy_level(bytes) || is_esp_level(bytes)
    {
        let level = if bytes[0] == b'[' { bytes[1] } else { bytes[0] };
        return level_name(level);
    }
    "RAW"
}

/// 把已检查等级字节映射为静态文本；byte 为 V/D/I/W/E，返回对应等级。
fn level_name(byte: u8) -> &'static str
{
    match byte
    {
        b'V' => "V",
        b'D' => "D",
        b'I' => "I",
        b'W' => "W",
        b'E' => "E",
        _ => "RAW",
    }
}

/// 匹配两种 JOY 行首；bytes 为原文，返回是否具有 V/D/I/W/E 等级。
fn is_joy_level(bytes: &[u8]) -> bool
{
    let bracket_form = bytes.len() >= 4 && bytes[0] == b'[' && bytes[2] == b']' && bytes[3] == b'[';
    let plain_form = bytes.len() >= 3 && bytes[1] == b' ' && bytes[2] == b'[';
    if bracket_form
    {
        return is_level_byte(bytes[1]);
    }
    plain_form && is_level_byte(bytes[0])
}

/// 匹配 ESP_LOG 行首；bytes 为原文，返回是否为等级加毫秒括号。
fn is_esp_level(bytes: &[u8]) -> bool
{
    if bytes.len() < 5 || !is_level_byte(bytes[0]) || bytes[1] != b' ' || bytes[2] != b'('
    {
        return false;
    }
    let digits = bytes[3..].iter().take_while(|byte| byte.is_ascii_digit()).count();
    digits > 0 && bytes.get(3 + digits) == Some(&b')')
}

/// 判断等级字节；byte 为候选字符，返回是否属于五种 ESP 日志等级。
fn is_level_byte(byte: u8) -> bool
{
    matches!(byte, b'V' | b'D' | b'I' | b'W' | b'E')
}

impl RotatingLog
{
    /// 在 log_dir 新建带时间名称的日志；返回文件写者或目录/文件错误。
    pub fn create(log_dir: &Path) -> io::Result<Self>
    {
        let name = format!("serial-{}.log", Local::now().format("%Y%m%d-%H%M%S"));
        Self::with_limit(log_dir.join(name), LOG_MAX_BYTES, LOG_BACKUP_COUNT)
    }

    /// 打开指定日志；path 为当前文件，max_bytes/backups 为滚动参数，供小尺寸测试复用。
    pub fn with_limit(path: PathBuf, max_bytes: u64, backups: usize) -> io::Result<Self>
    {
        let (file, path) = crate::paths::create_output(&path)?; // 多开或快速重连不复用另一会话的日志。
        Ok(Self {
            path,
            file,
            len: 0,
            max_bytes,
            backups,
            rotate_to: None,
        })
    }

    /// 返回当前日志路径，供状态栏显示与复制。
    pub fn path(&self) -> &Path
    {
        &self.path
    }

    /// 追加一行；text 为正文，monitor 决定是否写 >>>，time 为行时间，返回写入错误。
    pub fn append_line(&mut self, text: &str, monitor: bool, time: DateTime<Local>) -> io::Result<()>
    {
        let prefix = if monitor { ">>> " } else { "" };
        let line = format!("[{}] {}{}\n", format_timestamp(time), prefix, text);
        if self.rotate_to.is_some() || self.len + line.len() as u64 > self.max_bytes // 先完成中断的改名；否则只在新行放不下时滚动。
        {
            self.rotate()?;
        }
        self.file.write_all(line.as_bytes())?;
        self.file.flush()?;
        self.len += line.len() as u64;
        Ok(())
    }

    /// 从上次成功的编号继续轮转；无外部参数，成功返回空值，失败返回文件系统错误。
    fn rotate(&mut self) -> io::Result<()>
    {
        self.file.flush()?;
        if self.backups == 0 // 不保留备份时只清空当前文件。
        {
            self.file = OpenOptions::new().write(true).truncate(true).open(&self.path)?;
            self.len = 0;
            return Ok(());
        }
        let target = self.rotate_to.unwrap_or(self.backups); // 从最老目标开始；已移动的编号不再动。
        if target > 0 // 还有文件要改名，先取得全部相关文件的删除共享权，再动任何一个编号。
        {
            let mut guards = Vec::with_capacity(target + 1); // 仅滚动时短暂保留句柄，阻止新查看器在检查后拒绝改名。
            for index in 0..=target // 当前文件必须存在；尚未生成的备份保留空位。
            {
                let path = backup_path(&self.path, index); // 待检查的当前文件或编号备份。
                let guard = match OpenOptions::new().access_mode(DELETE).open(&path) // 存在的文件保留句柄，尚未生成的备份不创建。
                {
                    Ok(file) => Some(file),
                    Err(error) if index != 0 && error.kind() == io::ErrorKind::NotFound => None,
                    Err(error) => return Err(error),
                };
                guards.push(guard);
            }
            for index in (1..=target).rev() // 从大编号向小编号腾位置；不单独删除最老备份。
            {
                guards.pop(); // Windows 替换目标前，释放本次检查持有的目标句柄。
                if guards[index - 1].is_some() // 源文件存在才移动，空编号不影响其余历史。
                {
                    fs::rename(backup_path(&self.path, index - 1), backup_path(&self.path, index))?;
                }
                self.rotate_to = Some(index - 1);
            }
        }
        self.file = File::create_new(&self.path)?; // 不能截断其他进程刚创建的同名文件。
        self.len = 0;
        self.rotate_to = None;
        Ok(())
    }
}

/// 生成日志路径；path 为当前文件，index 为序号（0 为当前文件），返回完整路径。
fn backup_path(path: &Path, index: usize) -> PathBuf
{
    if index == 0 // 当前文件没有 .N 后缀。
    {
        return path.to_owned();
    }
    let mut name = path.as_os_str().to_os_string();
    name.push(format!(".{index}"));
    PathBuf::from(name)
}

#[cfg(test)]
mod tests
{
    use super::*;
    use std::time::{SystemTime, UNIX_EPOCH};

    const TEST_TIME: &str = "12:34:56.789";
    const TEST_TIME_RFC: &str = "2026-01-02T12:34:56.789+08:00";

    /// 建立独立测试目录；返回本次日志路径，避免并行测试互相删除文件。
    fn test_log_path() -> PathBuf
    {
        let nonce = SystemTime::now().duration_since(UNIX_EPOCH).unwrap().as_nanos();
        std::env::current_dir()
            .unwrap()
            .join("target")
            .join("serial-log-tests")
            .join(format!("{}-{nonce}", std::process::id()))
            .join("serial.log")
    }

    /// 用固定时间写测试行；log 为小容量写者，text 为正文，返回写入错误。
    fn append_test_line(log: &mut RotatingLog, text: &str)
    {
        let time = DateTime::parse_from_rfc3339("2026-01-02T12:34:56.789+08:00")
            .unwrap()
            .with_timezone(&Local);
        log.append_line(text, false, time).unwrap();
    }

    #[test]
    fn rolling_keeps_numbered_backups_and_monitor_prefix()
    {
        let path = test_log_path();
        let mut log = RotatingLog::with_limit(path.clone(), 80, 2).unwrap();
        append_test_line(&mut log, "first");
        append_test_line(&mut log, "second");
        log.append_line("notice", true, Local::now()).unwrap();
        append_test_line(&mut log, "third");
        append_test_line(&mut log, "fourth");
        append_test_line(&mut log, "fifth");
        append_test_line(&mut log, "sixth");
        assert!(backup_path(&path, 1).exists());
        assert!(backup_path(&path, 2).exists());
        assert!(!backup_path(&path, 3).exists());
        assert!(fs::read_to_string(&path).unwrap().contains("sixth"));
        assert!(
            fs::read_to_string(backup_path(&path, 1))
                .unwrap()
                .contains("fifth")
        );
        assert!(
            fs::read_to_string(backup_path(&path, 2))
                .unwrap()
                .contains(">>> notice")
        );
        drop(log);
        fs::remove_dir_all(path.parent().unwrap()).unwrap();
    }

    /// 模拟查看器禁止改名；无参数，断言四个位置反复失败不丢历史，解锁只滚动一次。
    #[test]
    fn rotation_sharing_violation_keeps_every_generation_until_recovery()
    {
        use std::os::windows::fs::OpenOptionsExt;
        use winapi::um::winnt::{FILE_SHARE_READ, FILE_SHARE_WRITE};
        for locked in 0..=3 // 0 是当前文件，1 至 3 是从新到旧的备份。
        {
            let dir = tempfile::tempdir().unwrap(); // 各种占用位置使用独立目录。
            let path = dir.path().join("serial.log"); // 只写临时数据，不使用设备。
            let mut log = RotatingLog::with_limit(path.clone(), 20, 3).unwrap(); // 每份只容纳一行。
            for text in ["A", "B", "C", "D"] // 写满三份备份及当前文件。
            {
                append_test_line(&mut log, text);
            }
            let paths = [path.clone(), backup_path(&path, 1), backup_path(&path, 2), backup_path(&path, 3)]; // 依次为 D/C/B/A。
            let original = paths.each_ref().map(|file| fs::read(file).unwrap()); // 逐字节检查历史而非只检查文件名。
            let reader = OpenOptions::new().read(true).share_mode(FILE_SHARE_READ | FILE_SHARE_WRITE)
                .open(&paths[locked]).unwrap(); // 允许写入，但不允许改名或删除。
            for _ in 0..4 // 多次失败不能反复淘汰最老一份。
            {
                assert!(log.append_line("E", false, Local::now()).is_err());
                for (index, file) in paths.iter().enumerate() // 检查每个编号的内容没有变化。
                {
                    assert_eq!(fs::read(file).ok().as_ref(), Some(&original[index]), "锁定 {locked}，检查 {index}");
                }
            }
            drop(reader);
            append_test_line(&mut log, "E");
            assert!(fs::read_to_string(&path).unwrap().ends_with(" E\n"));
            for index in 1..=3 // 恢复后旧文件只后移一格，淘汰 A。
            {
                assert_eq!(fs::read(&paths[index]).unwrap(), original[index - 1]);
            }
            assert_eq!(fs::read_dir(dir.path()).unwrap().count(), paths.len());
        }
    }

    /// 模拟当前文件改名后原名被抢占；无参数，检查短行也不写入备份或截断其他会话。
    #[test]
    fn interrupted_rotation_never_truncates_another_session()
    {
        let dir = tempfile::tempdir().unwrap(); // 隔离两个写者的所有数据。
        let path = dir.path().join("serial.log"); // 两个会话碰巧使用同一个首选名。
        let backup = backup_path(&path, 1); // 本会话改名前的日志。
        let mut log = RotatingLog::with_limit(path.clone(), 128, 2).unwrap(); // 新短行不会自行触及阈值。
        append_test_line(&mut log, "original");
        fs::rename(&path, &backup).unwrap();
        log.rotate_to = Some(0); // 还原刚把当前文件改为 .1、尚未新建文件的时刻。
        fs::write(&path, b"other session").unwrap();
        let original = fs::read(&backup).unwrap(); // 重试前的完整字节。
        for _ in 0..3 // 对方仍占有原名时，不能回头再次改动备份。
        {
            assert_eq!(log.append_line("x", false, Local::now()).unwrap_err().kind(), io::ErrorKind::AlreadyExists);
            assert_eq!(fs::read(&path).unwrap(), b"other session");
            assert_eq!(fs::read(&backup).unwrap(), original);
            assert!(!backup_path(&path, 2).exists());
        }
        fs::rename(&path, dir.path().join("other.log")).unwrap();
        append_test_line(&mut log, "recovered");
        assert!(fs::read_to_string(&path).unwrap().ends_with(" recovered\n"));
        assert_eq!(fs::read(&backup).unwrap(), original);
    }

    #[test]
    fn formats_levels_and_ansi_like_reference()
    {
        assert_eq!(
            format_timestamp(
                DateTime::parse_from_rfc3339(TEST_TIME_RFC)
                    .unwrap()
                    .with_timezone(&Local)
            ),
            TEST_TIME
        );
        assert_eq!(strip_ansi("\u{1b}[31mI (12) tag: ok\u{1b}[0m"), "I (12) tag: ok");
        assert_eq!(parse_level("[W][boot]"), "W");
        assert_eq!(parse_level("D [time]"), "D");
        assert_eq!(parse_level("E (123) tag"), "E");
        assert_eq!(parse_level("plain"), "RAW");
    }
}
