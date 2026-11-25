use std::fs;
use std::path::{Path, PathBuf};

use crate::{AudioError, Result};

pub const WAV_CONTENT_TYPE: &str = "audio/wav";
pub const WAV_CACHE_CONTROL: &str = "no-store";

/// 只公开一个 WAV 的 HTTP 映射；路径精确相等才返回文件，不支持目录或查询参数。
#[derive(Debug)]
pub struct SingleFileMapping
{
    route: String,
    file: PathBuf,
    content_length: u64,
}

impl SingleFileMapping
{
    /// 建立单文件映射；`route` 是 `/名字.wav`，`file` 是唯一允许公开的文件。
    pub fn new(route: &str, file: impl AsRef<Path>) -> Result<Self>
    {
        // 路径不是单层安全 WAV 名时，在访问文件前直接拒绝。
        if !is_safe_route(route)
        {
            return Err(AudioError::InvalidHttpPath(route.into()));
        }
        let file = fs::canonicalize(file)?;
        let metadata = fs::metadata(&file)?;

        // 目录、设备或其他非普通文件不能作为播放下载源。
        if !metadata.is_file()
        {
            return Err(AudioError::InvalidHttpFile(file));
        }
        Ok(Self
        {
            route: route.into(),
            file,
            content_length: metadata.len(),
        })
    }

    /// 解析 HTTP 请求目标；`request_target` 含原始路径，只有精确匹配才返回文件。
    pub fn resolve(&self, request_target: &str) -> Option<&Path>
    {
        // 查询串、不同路径和编码形式都不映射到文件。
        if request_target != self.route
        {
            return None;
        }
        Some(&self.file)
    }

    /// 返回映射的公开路径；无参数。
    pub fn route(&self) -> &str
    {
        &self.route
    }

    /// 返回创建映射时的文件字节数；无参数，可用于 `Content-Length`。
    pub fn content_length(&self) -> u64
    {
        self.content_length
    }
}

/// 检查单层 WAV 路径；`route` 是候选请求路径，返回是否只含安全文件名。
fn is_safe_route(route: &str) -> bool
{
    let Some(name) = route.strip_prefix('/').and_then(|path| path.strip_suffix(".wav"))
    else
    {
        return false;
    };

    // 空文件名、点号、分隔符和百分号均不在允许字符集中。
    if name.is_empty()
    {
        return false;
    }
    name.bytes().all(|byte| byte.is_ascii_alphanumeric() || byte == b'-' || byte == b'_')
}

#[cfg(test)]
mod tests
{
    use super::*;
    use tempfile::tempdir;

    const ROUTE: &str = "/0123456789abcdef0123456789abcdef.wav";

    #[test]
    // 精确请求应得到唯一规范化文件，并暴露长度和固定响应头值。
    fn resolves_only_selected_file()
    {
        let directory = tempdir().expect("临时目录应创建成功");
        let path = directory.path().join("selected.wav");
        fs::write(&path, [1, 2, 3, 4]).expect("测试文件应写入成功");
        let mapping = SingleFileMapping::new(ROUTE, &path).expect("安全映射应创建成功");
        assert_eq!(mapping.resolve(ROUTE), Some(fs::canonicalize(path).unwrap().as_path()));
        assert_eq!(mapping.route(), ROUTE);
        assert_eq!(mapping.content_length(), 4);
        assert_eq!(WAV_CONTENT_TYPE, "audio/wav");
        assert_eq!(WAV_CACHE_CONTROL, "no-store");
    }

    #[test]
    // 其他路径、查询串、片段和编码路径都不得命中文件。
    fn rejects_non_exact_request_targets()
    {
        let directory = tempdir().expect("临时目录应创建成功");
        let path = directory.path().join("selected.wav");
        fs::write(&path, [1]).expect("测试文件应写入成功");
        let mapping = SingleFileMapping::new(ROUTE, &path).expect("安全映射应创建成功");
        let rejected = ["/other.wav", "/../selected.wav", "/%2e%2e/selected.wav", "/a.wav?x=1"];
        for request in rejected
        {
            assert_eq!(mapping.resolve(request), None);
        }
        assert_eq!(mapping.resolve(&(ROUTE.to_owned() + "?x=1")), None);
    }

    #[test]
    // 建映射时拒绝多级目录、反斜杠、点号、查询串和非 WAV 后缀。
    fn rejects_unsafe_mapping_routes()
    {
        let rejected = ["a.wav", "/a/b.wav", "/..wav", "/a.b.wav", "/a%20.wav", "/a.mp3"];
        for route in rejected
        {
            assert!(matches!(
                SingleFileMapping::new(route, "unused"),
                Err(AudioError::InvalidHttpPath(_))
            ));
        }
    }

    #[test]
    // 目录即使存在也不能映射为下载文件。
    fn rejects_directory_mapping()
    {
        let directory = tempdir().expect("临时目录应创建成功");
        assert!(matches!(
            SingleFileMapping::new(ROUTE, directory.path()),
            Err(AudioError::InvalidHttpFile(_))
        ));
    }
}
