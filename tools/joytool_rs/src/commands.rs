/* ========================== 命令表框架卡 ==========================
 * 职责：读写 commands.json、维护回包名称并导入 sscom ini。
 *
 * 来源（入口 4）          关键链路（本模块）                    去向（出口 3）
 * ① commands.json ─► CommandBook::load ─► serde 默认值补齐 ─► 命令行列表
 * ② 编辑器 ─► update_row ─► 保留扩展字段 ─► ListView / 发送线程
 * ③ sscom ini ─► import_ini ─► GBK 解码 + N 项配对 ─► 追加命令
 * ④ 保存按钮 ─► save ─► UTF-8 缩进 JSON ─► commands.json
 *
 * 时序：读取 → 编辑 → 重建回包表 → 保存 → 循环/单次发送
 * ================================================================== */

use winapi::um::stringapiset::MultiByteToWideChar;
use winapi::um::winnls::MB_ERR_INVALID_CHARS;
use serde::{Deserialize, Serialize};
use serde_json::{Map, Value};
use std::collections::{BTreeMap, HashMap};
use std::fs;
use std::io;
use std::path::Path;

const DEFAULT_DELAY_MS: i64 = 1000;
const DEFAULT_COMMANDS: &str = include_str!("../../joytool/commands.json");

/// 一条可编辑命令；扩展字段保留回包解码信息及未来新增字段。
#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct CommandRow {
    #[serde(default)]
    pub label: String,
    #[serde(default = "default_true")]
    pub hex: bool,
    #[serde(default)]
    pub data: String,
    #[serde(default = "default_delay")]
    pub delay_ms: i64,
    #[serde(rename = "loop", default = "default_true")]
    pub loop_enabled: bool, // 是否参加循环发送；与 Python 共用 JSON 的 loop 字段。
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub fmt: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub response_label: Option<String>,
    #[serde(flatten)]
    pub extra: Map<String, Value>,
}

impl Default for CommandRow {
    fn default() -> Self {
        Self {
            label: String::new(),
            hex: true,
            data: String::new(),
            delay_ms: DEFAULT_DELAY_MS,
            loop_enabled: false,
            fmt: None,
            response_label: None,
            extra: Map::new(),
        }
    }
}

/// 回包显示名称与解码类型；名称冲突时名称为 None。
#[derive(Clone, Debug)]
pub struct ResponseSpec {
    pub name: Option<String>,
    pub format: String,
}

/// 命令表唯一数据所有者，界面与循环线程使用快照避免读写竞争。
#[derive(Default)]
pub struct CommandBook {
    rows: Vec<CommandRow>,
}

impl CommandBook {
    /// 从 path 读取命令；文件不存在时使用内嵌的 Python 版默认命令。
    pub fn load(path: &Path) -> io::Result<Self> {
        let text = match fs::read_to_string(path) {
            Ok(text) => text,
            Err(error) if error.kind() == io::ErrorKind::NotFound => DEFAULT_COMMANDS.to_string(),
            Err(error) => return Err(error),
        };
        let mut rows: Vec<CommandRow> = serde_json::from_str(&text)
            .map_err(|error| io::Error::new(io::ErrorKind::InvalidData, error))?;
        for row in &mut rows
        {
            // 早期 Rust 版额外写入 loop_enabled，它记录了当时实际编辑的勾选值。
            if let Some(Value::Bool(enabled)) = row.extra.remove("loop_enabled")
            {
                row.loop_enabled = enabled;
            }
        }
        Ok(Self { rows })
    }

    /// 返回当前所有命令，顺序与 JSON 和界面一致。
    pub fn rows(&self) -> &[CommandRow] {
        &self.rows
    }

    /// 返回一行供编辑器读取；越界时返回 None。
    pub fn row(&self, index: usize) -> Option<&CommandRow> {
        self.rows.get(index)
    }

    /// 整体替换一行，保留 fmt、response_label 和未知字段。
    pub fn update_row(&mut self, index: usize, row: CommandRow) -> bool {
        let Some(slot) = self.rows.get_mut(index) else {
            return false;
        };
        *slot = row;
        true
    }

    /// 切换循环或 HEX 列，field 只接受 loop 或 hex。
    pub fn toggle_field(&mut self, index: usize, field: &str) -> bool {
        let Some(row) = self.rows.get_mut(index) else {
            return false;
        };
        match field {
            "loop" => row.loop_enabled = !row.loop_enabled,
            "hex" => row.hex = !row.hex,
            _ => return false,
        }
        true
    }

    /// 在末尾新增一条空命令并返回其下标。
    pub fn add_row(&mut self) -> usize {
        self.rows.push(CommandRow::default());
        self.rows.len() - 1
    }

    /// 删除选中行；下标无效时不改变命令表。
    pub fn delete_row(&mut self, index: usize) -> bool {
        if index >= self.rows.len() {
            return false;
        }
        self.rows.remove(index);
        true
    }

    /// 将全部命令按 UTF-8、两空格缩进写入 path。
    pub fn save(&self, path: &Path) -> io::Result<()> {
        let text = serde_json::to_string_pretty(&self.rows)
            .map_err(|error| io::Error::new(io::ErrorKind::InvalidData, error))?;
        crate::paths::write_config(path, (text + "\n").as_bytes(), true)
    }

    /// 从 self 的命令行构建回包表；返回响应命令字对应的名称及格式，名称冲突时不显示名称。
    pub fn response_specs(&self) -> HashMap<u16, ResponseSpec>
    {
        let mut specs = HashMap::new(); // 仅有效且声明了解码格式的 AT 请求参与映射。
        for row in &self.rows
        {
            let Some(format) = row.fmt.as_ref().filter(|fmt| !fmt.is_empty()) else // 缺少 fmt 或空串均不解码。
            {
                continue;
            };
            let Some(request) = jproto::send::request_aid_of(&row.data, row.hex) else // 共用协议库校验 HEX、帧头及最小长度。
            {
                continue;
            };
            let name = row.response_label.clone().or_else(|| Some(row.label.clone())); // 显式回包名优先于命令备注。
            merge_response_spec(&mut specs, request | 0x8000, name, format.clone());
        }
        specs
    }

    /// 从 path 指定的 GBK 文件追加配对命令；返回新增条数，读文件或转换延时失败时返回错误。
    pub fn import_ini(&mut self, path: &Path) -> io::Result<usize>
    {
        let raw = fs::read(path)?; // 原始输入不做 BOM 或换行转换。
        let text = decode_ini_gbk(&raw); // 解码后再识别 Python 支持的行尾。
        let (meta, data) = parse_ini_entries(&text); // 说明项和数据项分别按编号取最后一条。
        let mut added = 0; // 只统计真正追加的非空命令。
        for index in sorted_shared_indices(&meta, &data)
        {
            if let Some(row) = make_ini_row(index, &meta, &data)? // 有效配对且内容不为空才追加。
            {
                self.rows.push(row);
                added += 1;
            }
        }
        Ok(added)
    }
}

/// serde 缺省延时固定为 1000 ms。
fn default_delay() -> i64 {
    DEFAULT_DELAY_MS
}

/// serde 缺省布尔值用于 hex 和 loop 字段。
fn default_true() -> bool {
    true
}

/// 合并同一响应命令字；名称不一致时明确清空名称。
fn merge_response_spec(
    specs: &mut HashMap<u16, ResponseSpec>,
    aid: u16,
    name: Option<String>,
    format: String,
) {
    let resolved = match specs.get(&aid) {
        Some(previous) if previous.name != name => None,
        _ => name,
    };
    specs.insert(aid, ResponseSpec { name: resolved, format });
}

/// 按 Python 的 gbk/replace 解释 raw：错误只消耗一个字节，以便下个字节重新配对。
/// 返回解码文本；不把 Windows 自定义字区、单字节欧元符或 BOM 当作 GBK 扩展。
fn decode_ini_gbk(mut raw: &[u8]) -> String
{
    let mut text = String::with_capacity(raw.len()); // 通常大半是 ASCII 编号和数据。
    while let Some((&first, rest)) = raw.split_first() // first 是当前未消费的首字节。
    {
        if first.is_ascii() // ASCII 数据和控制字符均原样保留。
        {
            text.push(char::from(first));
        }
        else if (0x81..=0xfe).contains(&first) && matches!(rest.first(), Some(0x40..=0x7e | 0x80..=0xfe)) // 合法双字节起头且下一字节落在尾字节范围。
        {
            let mut wide = 0u16; // CP936 的双字节字符只需一个 UTF-16 单元。
            // SAFETY: 已确认 raw 至少两字节；输出指针指向一个可写单元，调用不保留指针。
            let count = unsafe { MultiByteToWideChar(936, MB_ERR_INVALID_CHARS, raw.as_ptr().cast(), 2, &mut wide, 1) };
            if count == 1 && !(0xe000..=0xf8ff).contains(&wide) // 转换成功且不是 CP936 为未分配码位映射的私用字符。
            {
                text.push(char::from_u32(u32::from(wide)).unwrap_or(char::REPLACEMENT_CHARACTER));
                raw = &rest[1..];
                continue;
            }
            text.push(char::REPLACEMENT_CHARACTER);
        }
        else // 孤立的高字节或不可能组成 GBK 的字节对。
        {
            text.push(char::REPLACEMENT_CHARACTER);
        }
        raw = rest;
    }
    text
}

/// 读取延时中的 GBK 数字；非纯数字返回 None，纯数字不能转成 u64 时明确报错。
fn ini_number(text: &str) -> io::Result<Option<i64>>
{
    if text.is_empty() // Python 对空串的 isdigit 判定为假。
    {
        return Ok(None);
    }
    let mut value = Some(0i64); // 溢出或遇到圈号后仍须检查其余字符是否含非数字。
    for ch in text.chars()
    {
        let digit = match ch // GBK 可编码的十进制字符为半角和全角 0..9。
        {
            '0'..='9' => u32::from(ch) - u32::from('0'),
            '０'..='９' => u32::from(ch) - u32::from('０'),
            '①'..='⑨' | '⑴'..='⑼' | '⒈'..='⒐' => // Python isdigit 为真，但 int 拒绝这种数字。
            {
                value = None;
                continue;
            }
            _ => return Ok(None),
        };
        value = value.and_then(|n| n.checked_mul(10)).and_then(|n| n.checked_add(i64::from(digit)));
    }
    value.map(Some).ok_or_else(|| io::Error::new(io::ErrorKind::InvalidData, format!("无法将 {text} 转成毫秒数")))
}

/// 从 text 取按编号分开的说明和数据映射；只有大写 N 开头的有效行参与配对。
fn parse_ini_entries(text: &str) -> (BTreeMap<u32, (String, String)>, BTreeMap<u32, (bool, String)>)
{
    let mut meta = BTreeMap::new(); // 编号对应的备注与延时。
    let mut data = BTreeMap::new(); // 编号对应的 HEX 标志和数据。
    // CRLF 中间的空段不含 N 项，和 splitlines 把 CRLF 当一个边界的结果相同。
    for (index, rest) in text.split(crate::TEXT_LINE_ENDS).filter_map(parse_ini_line)
    {
        if index > 100 // 说明项比数据项编号大 100。
        {
            parse_ini_meta(&mut meta, index - 100, rest);
        }
        else
        {
            parse_ini_data(&mut data, index, rest);
        }
    }
    (meta, data)
}

/// 从 line 取 Python 正则 \d+ 能匹配的编号；圈号数字虽然 isdigit 为真，但不属于 \d。
fn parse_ini_line(line: &str) -> Option<(u32, &str)>
{
    let body = line.trim().strip_prefix('N')?; // 小写 n 不参与配对。
    let (number, rest) = body.split_once('=')?; // 只拆第一个等号，payload 可含等号。
    Some((ini_index_number(number)?, rest))
}

/// 读取编号中的半角或全角十进制数字；空串、符号、圈号及溢出均返回 None。
fn ini_index_number(text: &str) -> Option<u32>
{
    if text.is_empty() // Python 的 \d+ 至少需要一个数字。
    {
        return None;
    }
    let mut value = 0u32; // 编号只用于配对，超出 u32 的项不可能与数据项形成有效组合。
    for ch in text.chars()
    {
        let digit = match ch // GBK 中属于 Unicode 十进制数字的只有半角和全角 0..9。
        {
            '0'..='9' => u32::from(ch) - u32::from('0'),
            '０'..='９' => u32::from(ch) - u32::from('０'),
            _ => return None,
        };
        value = value.checked_mul(10)?.checked_add(digit)?;
    }
    Some(value)
}

/// 保存 ini 的备注与延时字段。
fn parse_ini_meta(meta: &mut BTreeMap<u32, (String, String)>, index: u32, rest: &str) {
    let parts: Vec<&str> = rest.splitn(3, ',').collect();
    if parts.len() >= 3 {
        meta.insert(index, (parts[1].trim().to_string(), parts[2].trim().to_string()));
    }
}

/// 保存 ini 的 HEX 标记与数据字段。
fn parse_ini_data(data: &mut BTreeMap<u32, (bool, String)>, index: u32, rest: &str) {
    if let Some((kind, payload)) = rest.split_once(',') {
        data.insert(index, (kind.trim().eq_ignore_ascii_case("H"), payload.trim().to_string()));
    }
}

/// 返回两类条目都存在的编号，顺序与 ini 编号一致。
fn sorted_shared_indices(
    meta: &BTreeMap<u32, (String, String)>,
    data: &BTreeMap<u32, (bool, String)>,
) -> Vec<u32> {
    meta.keys().filter(|index| data.contains_key(index)).copied().collect()
}

/// 用 index 配对 meta 的备注和延时、data 的 HEX 和内容；缺项或空内容返回 None，非法数字报告错误。
fn make_ini_row(
    index: u32,
    meta: &BTreeMap<u32, (String, String)>,
    data: &BTreeMap<u32, (bool, String)>,
) -> io::Result<Option<CommandRow>>
{
    let (Some((hex, payload)), Some((label, delay))) = (data.get(&index), meta.get(&index)) else // 两类数据必须都有。
    {
        return Ok(None);
    };
    if payload.is_empty() // 空数据不产生命令，也不检查其延时。
    {
        return Ok(None);
    }
    Ok(Some(CommandRow
    {
        label: label.clone(),
        hex: *hex,
        data: payload.clone(),
        delay_ms: ini_number(delay)?.unwrap_or(DEFAULT_DELAY_MS),
        loop_enabled: true,
        ..CommandRow::default()
    }))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn default_commands_keep_response_formats() {
        let book = CommandBook::load(Path::new("definitely-missing-commands.json")).unwrap();
        let specs = book.response_specs();
        assert_eq!(specs[&0x8103].name.as_deref(), Some("获取版本"));
        assert_eq!(specs[&0x8FEE].format, "audio_test");
    }

    #[test]
    fn edit_preserves_unknown_fields() {
        let mut row = CommandRow::default();
        row.fmt = Some("u8".into());
        row.extra.insert("future".into(), Value::Bool(true));
        let text = serde_json::to_string(&row).unwrap();
        let decoded: CommandRow = serde_json::from_str(&text).unwrap();
        assert_eq!(decoded.fmt.as_deref(), Some("u8"));
        assert_eq!(decoded.extra["future"], Value::Bool(true));
    }

    /// Python 版允许保存负延时；读取这种 commands.json 时不能整表失败，保存后仍保留原值。
    #[test]
    fn python_negative_delay_round_trips() {
        let dir = tempfile::tempdir().unwrap(); // 只在临时目录读写命令文件。
        let path = dir.path().join("commands.json"); // 模拟 Python 版写出的负延时行。
        fs::write(&path, r#"[{"label":"负延时","hex":true,"data":"01","delay_ms":-5,"loop":true}]"#).unwrap();
        let book = CommandBook::load(&path).unwrap(); // 读取失败会让界面丢掉整张命令表。
        assert_eq!(book.rows()[0].delay_ms.to_string(), "-5");
        book.save(&path).unwrap(); // 保存必须原样写回，不能改成 1000。
        assert!(fs::read_to_string(&path).unwrap().contains("\"delay_ms\": -5"));
    }

    #[test]
    fn conflicting_response_names_are_hidden() {
        let mut book = CommandBook::default();
        let mut first = CommandRow::default();
        first.label = "first".into();
        first.data = "41 54 00 01 04 1E 00 00 BA".into();
        first.fmt = Some("status".into());
        let mut second = first.clone();
        second.label = "second".into();
        book.rows = vec![first, second];
        assert_eq!(book.response_specs()[&0x841E].name, None);
    }

    /// 以 Python 实际导入的行作为期望，核对 GBK 文件的分隔、配对和延时；无参数。
    #[test]
    fn ini_matches_python_rows_for_each_separator()
    {
        let lines = [ // 乱序、重复、不完整、空 payload、全角数字，以及不应识别的小写和带符号编号。
            "N3=T,旧", "N103=0,旧,9", "N２=h,02", "N１０２=0,全角,１2３",
            "N1=H,FF", "N101=0,正号,+12", "N3=t,末条,带逗号", "N103=0,负号,-5",
            "N104=0,孤项,5", "N5=T,孤项", "N6=T, ", "N106=0,空载,7",
            "N7=T,空延时", "N107=0,空延时,", "n1=h,错误", "N+1=h,错误", "N101=字段不全",
            "N①=T,圈号", "N⑴=T,圈号", "N⒈=T,圈号", // Python 的 \d 不匹配圈号，不能覆盖前面的数据项。
        ];
        let dir = tempfile::tempdir().unwrap(); // 不接触实际命令文件。
        let file = dir.path().join("sscom.ini"); // 各种行尾轮流覆盖同一个临时输入。
        for end in ["\n", "\r\n", "\r", "\x0b", "\x0c", "\x1c", "\x1d", "\x1e"]
        {
            fs::write(&file, encoding_rs::GBK.encode(&lines.join(end)).0).unwrap();
            let mut book = CommandBook::default(); // 每个样例从空表开始，不能沿用上一轮数据。
            assert_eq!(book.import_ini(&file).unwrap(), 4, "{end:?}");
            let rows: Vec<_> = book.rows().iter().map(|r| (r.label.as_str(), r.hex, r.data.as_str(), r.delay_ms, r.loop_enabled)).collect(); // 依编号比较五个可编辑字段。
            assert_eq!(rows, [("正号", true, "FF", 1000, true), ("全角", true, "02", 123, true),
                              ("负号", false, "末条,带逗号", 1000, true), ("空延时", false, "空延时", 1000, true)], "{end:?}");
        }
    }

    /// 非法字节逐个替换、可重新起头的字节不能吞掉，也不识别 UTF-8 BOM；无参数。
    #[test]
    fn ini_uses_gbk_replacement_without_bom_sniffing()
    {
        let dir = tempfile::tempdir().unwrap(); // 隔离带非法编码的输入。
        let file = dir.path().join("invalid.ini"); // 第一条带 BOM 的 N 不应被匹配。
        fs::write(&file, b"\xef\xbb\xbfN1=T,ignored\nN101=0,bom,8\nN2=T,\xa1@\x81\x30\x81\x30\nN102=0,\x80\xff,9").unwrap();
        let mut book = CommandBook::default(); // 读取真实文件，不在解码后才构造测试数据。
        assert_eq!(book.import_ini(&file).unwrap(), 1);
        assert_eq!(book.rows()[0].label, "��");
        assert_eq!(book.rows()[0].data, "�@�0�0");
    }

    /// 无法转为整数的圈号数字不能悄悄变成一秒；无参数。
    #[test]
    fn ini_reports_unconvertible_digit_delay()
    {
        let dir = tempfile::tempdir().unwrap(); // 错误输入仅放在临时目录。
        let path = dir.path().join("digit.ini"); // 用 GBK 可表示的圈号数字触发 Python 的 int 错误。
        fs::write(&path, encoding_rs::GBK.encode("N1=T,x\nN101=0,label,①").0).unwrap();
        assert!(CommandBook::default().import_ini(&path).is_err());
    }

    /// 坏帧或无 fmt 的命令不可抢用同一请求字的回包名；无参数，不发送任何帧。
    #[test]
    fn invalid_commands_do_not_replace_response_specs()
    {
        let mut book = CommandBook::default(); // 以一条有效查询作回包表基线。
        let valid = CommandRow // 唯一应进入回包表的版本命令。
        {
            label: "版本".into(),
            data: "41 54 00 01 01 03 00 00 9A".into(),
            fmt: Some("str".into()),
            ..CommandRow::default()
        };
        book.rows.push(valid.clone());
        for (data, fmt) in [("00 00 00 00 01 03 00 00", "u8"), ("415400010103", "u8"),
                            ("41540001010300xx", "u8"), ("41540001010300009A", "")]
        {
            book.rows.push(CommandRow
            {
                label: "不能作为回包名".into(),
                data: data.into(),
                fmt: Some(fmt.into()),
                ..valid.clone()
            });
            let specs = book.response_specs(); // 检查实际映射，而不只检查 HEX 校验函数。
            assert_eq!(specs[&0x8103].name.as_deref(), Some("版本"), "{data}");
            assert_eq!(specs[&0x8103].format, "str", "{data}");
        }
    }

}
