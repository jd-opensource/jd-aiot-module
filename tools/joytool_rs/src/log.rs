/* ========================== 日志模型框架卡 ==========================
 * 职责：有界保存日志、等级/搜索过滤、暂停与匹配定位。
 *
 * 来源（入口 5）          关键链路（本模块）                    去向（出口 3）
 * ① 串口/文件 ─► push/extend ─► 容量检查 → 过滤判断 ─► Append/Refresh/Skip
 * ② 等级/搜索 ─► set_filter ─► 重建可见索引 ─► RichTextBox 全量刷新
 * ③ 暂停/继续 ─► set_paused ─[继续]─► Refresh ─► 补入暂停期间日志
 * ④ 上/下匹配 ─► search_next ─► 当前匹配 ─► UTF-16 范围
 * ⑤ 清屏 ─► clear ─► 清空内存 ─► 空日志控件
 *
 * [前置条件] MON 始终可见；清屏不清文件与总接收计数；容量只丢最旧显示数据
 * ================================================================== */

use crate::ui::text;
use native_windows_gui as nwg;
use std::collections::{BTreeSet, VecDeque};
use std::fmt::Write as _;
use std::ops::Range;

pub use crate::serial::parse_level;

/// 一条日志的等级与正文，时间戳已经包含在正文中。
#[derive(Clone, Debug, PartialEq)]
pub struct LogLine {
    pub level: &'static str, // 静态等级名称，不为每条历史日志分配字符串。
    pub text: String,
}

#[cfg(test)]
impl LogLine {
    /// 从设备文本建立日志并识别 V/D/I/W/E/RAW。
    pub fn from_device(text: String) -> Self {
        let level = parse_level(&text);
        Self { level, text }
    }

    /// 建立工具自身 MON 日志。
    pub fn monitor(text: String) -> Self {
        Self { level: "MON", text }
    }
}

/// 搜索跳转结果，position 从 1 开始，line_index 是内存日志下标。
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct SearchMatch {
    pub line_index: usize,
    pub position: usize,
    pub count: usize,
}

/// 有界日志模型；文件记录由串口引擎负责，不随这里的旧行淘汰而删除。
pub struct LogBuffer {
    lines: VecDeque<LogLine>,
    string_bytes: usize, // 当前所有行正文字符串的已分配容量。
    capacity: usize,
    allowed: BTreeSet<String>,
    search: String,
    only_match: bool,
    paused: bool,
    visible_count: usize,
    matches: VecDeque<u64>, // 可见匹配行的绝对序号，淘汰首行不移动其余下标。
    highlight_terms: [String; 9],
    match_cursor: Option<usize>,
    evicted: u64,
}

impl LogBuffer {
    /// 建立日志模型，capacity 小于 1 时收敛为 1。
    pub fn new(capacity: usize) -> Self {
        let allowed = ["D", "I", "W", "E", "RAW"].into_iter().map(str::to_string).collect();
        let mut model = Self {
            lines: VecDeque::new(),
            string_bytes: 0,
            capacity: capacity.max(1),
            allowed,
            search: String::new(),
            only_match: false,
            paused: false,
            visible_count: 0,
            matches: VecDeque::new(),
            highlight_terms: std::array::from_fn(|_| String::new()),
            match_cursor: None,
            evicted: 0,
        };
        model.rebuild_filter();
        model
    }

    /// 保存 line；返回本次淘汰的可见前缀长度，单位为 RichEdit UTF-16 码元。
    pub fn push(&mut self, mut line: LogLine) -> u32
    {
        // 只在数据包含控制字符时分配新串；所有绘制与定位均使用同一份显示文本。
        if line.text.contains(['\x1b', '\r', '\t'])
        {
            line.text = crate::serial::strip_ansi(&line.text).replace('\r', "").replace('\t', "    ");
        }
        let mut removed = 0; // 控件只需删除实际可见的旧文本。
        // 先释放最旧行，避免满容量时 push_back 导致队列翻倍扩容。
        if self.lines.len() == self.capacity
        {
            let old = self.lines.pop_front().expect("容量至少为一行"); // 本次淘汰的逻辑行。
            self.string_bytes -= old.text.capacity();
            if self.is_visible(&old) // 过滤掉的行不占控件空间。
            {
                removed = text::utf16_len(&old.text) + 1;
                self.visible_count -= 1;
            }
            if self.matches.front() == Some(&self.evicted) // 仅移除仍在匹配表中的首行。
            {
                self.matches.pop_front();
                self.match_cursor = self.match_cursor.and_then(|cursor| cursor.checked_sub(1));
            }
            self.evicted += 1;
        }
        if self.is_visible(&line) // 等级和仅匹配过滤通过后才参与导航。
        {
            self.visible_count += 1;
            if self.is_match(&line) // 数字颜色槽不改变搜索结果。
            {
                self.matches.push_back(self.evicted + self.total() as u64);
            }
        }
        self.string_bytes += line.text.capacity();
        self.lines.push_back(line);
        removed
    }

    /// 清空显示数据与匹配状态，不修改磁盘日志。
    pub fn clear(&mut self) {
        self.lines = VecDeque::new(); // 手动清屏时释放已经增长的行槽和匹配表。
        self.matches = VecDeque::new();
        self.string_bytes = 0;
        self.match_cursor = None;
        self.visible_count = 0;
        self.evicted = 0;
    }

    /// 设置数字键 1..9 对应的高亮槽，空文本只清除该槽。
    pub fn set_highlight(&mut self, slot: usize, text: &str) {
        if slot < 9 {
            let term = text.replace("\r\n", "\n").replace('\r', "\n"); // 保留选择的首尾空格。
            if term.trim().is_empty() || self.highlight_terms[slot] == term // 空选择或再次选择同一词即取消。
            {
                self.highlight_terms[slot].clear();
            }
            else
            {
                self.highlight_terms[slot] = term;
            }
        }
    }

    /// 数字键 0 清空全部九槽高亮。
    pub fn clear_highlights(&mut self) {
        for term in &mut self.highlight_terms {
            term.clear();
        }
    }

    /// 设置等级集合、搜索词与仅匹配开关，并重建全部可见索引。
    pub fn set_filter(&mut self, allowed: BTreeSet<String>, search: String, only_match: bool) {
        self.allowed = allowed;
        self.search = search.trim().to_lowercase();
        self.only_match = only_match;
        self.rebuild_filter();
    }

    /// 设置暂停；恢复时调用方应全量刷新以补入暂停期间的行。
    pub fn set_paused(&mut self, paused: bool) {
        self.paused = paused;
    }

    /// 返回内存总行数（含被过滤行）。
    pub fn total(&self) -> usize {
        self.lines.len()
    }

    /// 返回当前过滤后的行数。
    pub fn visible_count(&self) -> usize {
        self.visible_count
    }

    /// 返回搜索命中总数。
    pub fn match_count(&self) -> usize {
        self.matches.len()
    }

    /// 返回因容量上限淘汰的旧行总数。
    pub fn evicted(&self) -> u64 {
        self.evicted
    }

    /// 返回是否暂停。
    pub fn is_paused(&self) -> bool {
        self.paused
    }

    /// 估算当前日志正文与队列容量开销，不含 RichEdit 自身缓冲。
    pub fn estimated_bytes(&self) -> usize {
        self.lines.capacity() * std::mem::size_of::<LogLine>()
            + self.matches.capacity() * std::mem::size_of::<u64>()
            + self.string_bytes
    }

    /// 向 control 提交一批变化；first 为本批首行绝对序号，None 重绘全部，removed 为淘汰长度，
    /// limit 为本次最多消费的行数，autoscroll 表示用户勾选自动滚动；返回已画到的绝对序号（不含）。
    pub fn render(&self, control: &nwg::RichTextBox, first: Option<u64>, removed: u32, limit: usize, autoscroll: bool) -> u64
    {
        // 跨行高亮可能覆盖前一批尾部；批首已被淘汰时控件里也没有可复用的正文。
        let full = first.is_none_or(|id| id < self.evicted) || self.highlight_terms.iter().any(|term| term.contains('\n'));
        if full // 全量重绘用 RTF 一次灌入，避免逐段设置字符格式导致大日志卡顿。
        {
            let rtf = self.build_rtf();
            text::update_view(control, 0, autoscroll, || text::replace_rtf(control, &rtf));
            return self.evicted + self.lines.len() as u64;
        }
        let start = (first.unwrap() - self.evicted) as usize; // 本批在环形队列的起点。
        let mut content = String::new(); // 仅保存本次写入的文本，段落符占一个码元。
        let mut runs: Vec<(Range<u32>, [u8; 3])> = Vec::new(); // 同色相邻行只向窗口设置一次格式。
        let mut end = 0; // UTF-16 累计偏移，不反复扫描已经构建的前缀。
        let mut consumed = 0; // 本次消费的行数，含被过滤行，保证剩余行能在下一次继续。
        for line in self.lines.range(start..).take(limit) // 一次插入过多非 ASCII 行会让 RichEdit 明显变慢。
        {
            consumed += 1;
            if !self.is_visible(line) // 过滤掉的行不占控件空间，但仍算本次消费。
            {
                continue;
            }
            let begin = end; // 当前行在本批内的起点。
            end += text::utf16_len(&line.text) + 1;
            content.push_str(&line.text);
            content.push('\r');
            let color = text::palette_color(line.level); // 等级色由活动主题统一提供。
            match runs.last_mut()
            {
                Some((range, previous)) if *previous == color => range.end = end,
                _ => runs.push((begin..end, color)),
            }
        }
        let painted_to = self.evicted + (start + consumed) as u64; // 本次画到的绝对位置，调用方据此续画。
        if removed == 0 && content.is_empty() // 没有新增可见行也没有旧行被淘汰。
        {
            return painted_to;
        }
        text::update_view(control, removed, autoscroll, ||
        {
            if removed > 0 // 只删除已被模型淘汰的可见前缀，不重绘其余历史。
            {
                text::replace_range(control, 0..removed, "");
            }
            let offset = text::text_length(control); // 新批次在现有控件末尾的插入位置。
            if !content.is_empty() // 纯裁剪不再发送空替换。
            {
                text::replace_range(control, offset..offset, &content);
            }
            for (range, color) in runs
            {
                text::paint_range(control, offset + range.start..offset + range.end, color, None);
            }
            for (slot, term) in self.highlight_terms.iter().enumerate().filter(|(_, term)| !term.is_empty())
            {
                let pattern = term.replace('\n', "\r"); // 与当前可见逻辑行之间的段落符一致。
                let mut byte = 0; // 上一次命中结尾的 UTF-8 位置。
                let mut pos = offset; // 同一位置对应的 RichEdit UTF-16 下标。
                for (found, matched) in content.match_indices(&pattern)
                {
                    pos += text::utf16_len(&content[byte..found]);
                    let next = pos + text::utf16_len(matched); // 命中范围的右边界。
                    text::paint_range(control, pos..next, [0; 3], Some(text::highlight_color(slot)));
                    byte = found + matched.len();
                    pos = next;
                }
            }
        });
        painted_to
    }

    /// 生成整篇 RTF；颜色表固定包含等级色、九槽高亮和搜索高亮。
    fn build_rtf(&self) -> String
    {
        let mut out = String::with_capacity(self.string_bytes + self.string_bytes / 4 + 1024);
        out.push_str("{\\rtf1\\ansi\\ansicpg1252\\deff0\\uc1{\\fonttbl{\\f0\\fmodern\\fcharset0 Consolas;}}{\\colortbl ;");
        for level in ["V", "D", "I", "W", "E", "RAW", "MON"] // 与 level_index 的固定下标一一对应。
        {
            let [r, g, b] = text::palette_color(level);
            let _ = write!(out, "\\red{r}\\green{g}\\blue{b};");
        }
        for slot in 0..9 // 数字键 1..9 的高亮背景色；搜索高亮复用第一槽颜色。
        {
            let [r, g, b] = text::highlight_color(slot);
            let _ = write!(out, "\\red{r}\\green{g}\\blue{b};");
        }
        out.push_str("}\\viewkind4\\pard\\f0\\fs20 ");

        // 把可见行拼成一份正文，跨行高亮只需在这份正文里查找一次。
        let mut combined = String::new();
        let mut line_starts = Vec::new();
        for line in self.lines.iter().filter(|line| self.is_visible(line))
        {
            line_starts.push(combined.len());
            combined.push_str(&line.text);
            combined.push('\r');
        }
        let line_end = |index: usize| line_starts.get(index + 1).map_or(combined.len() - 1, |next| next - 1);
        let mut spans: Vec<(usize, usize, usize, usize)> = Vec::new(); // 可见行序号、行内字节起止、高亮槽。
        for (slot, term) in self.highlight_terms.iter().enumerate().filter(|(_, term)| !term.is_empty())
        {
            let pattern = term.replace('\n', "\r"); // 与正文中的段落符一致。
            for (found, matched) in combined.match_indices(&pattern)
            {
                let match_end = found + matched.len();
                let mut line = line_starts.partition_point(|&start| start <= found).saturating_sub(1);
                while line < line_starts.len()
                {
                    let start = line_starts[line];
                    let end = line_end(line);
                    if start >= match_end // 后续行已经完全在命中范围之后。
                    {
                        break;
                    }
                    let local_start = found.max(start);
                    let local_end = match_end.min(end);
                    if local_start < local_end // 只记录与当前行真正相交的部分。
                    {
                        spans.push((line, local_start - start, local_end - start, slot));
                    }
                    line += 1;
                }
            }
        }
        spans.sort_by_key(|span| (span.0, span.3)); // 后设置的槽覆盖先设置的槽，与逐段着色顺序一致。

        let active_line = self.match_cursor.and_then(|cursor| self.matches.get(cursor))
            .and_then(|id| id.checked_sub(self.evicted)).map(|id| id as usize);
        let mut span_cursor = 0;
        let mut line_spans = Vec::new();
        let mut slots = Vec::new();
        let mut visible_index = 0;
        for (memory_index, line) in self.lines.iter().enumerate()
        {
            if !self.is_visible(line) // 过滤掉的行不进入控件。
            {
                continue;
            }
            let _ = write!(out, "\\cf{} ", level_index(line.level));
            let char_count = line.text.chars().count();
            slots.clear();
            slots.resize(char_count, None);
            if active_line == Some(memory_index) // 搜索定位行整行铺搜索高亮，数字槽随后覆盖命中部分。
            {
                slots.fill(Some(8)); // 搜索高亮与第一槽同色，避免颜色表超过 RichEdit 的 16 色上限。
            }
            line_spans.clear();
            while span_cursor < spans.len() && spans[span_cursor].0 == visible_index
            {
                let span = spans[span_cursor];
                line_spans.push((span.1, span.2, span.3));
                span_cursor += 1;
            }
            if !line_spans.is_empty() // 只有存在数字高亮的行才需要字节到字符的换算表。
            {
                let mut byte_to_char = vec![0usize; line.text.len() + 1];
                let mut char_index = 0;
                for (byte, _) in line.text.char_indices()
                {
                    byte_to_char[byte] = char_index; // 命中范围只落在字符边界，无需填多字节字符内部。
                    char_index += 1;
                }
                byte_to_char[line.text.len()] = char_index;
                for (start, end, slot) in &line_spans
                {
                    let start = byte_to_char[*start];
                    let end = byte_to_char[*end];
                    slots[start..end].fill(Some(8 + *slot));
                }
            }
            let mut active = 0;
            for (char_index, ch) in line.text.chars().enumerate()
            {
                let slot = slots[char_index].unwrap_or(0);
                if slot != active // 只在背景色变化时写一次控制字。
                {
                    let _ = write!(out, "\\highlight{slot} ");
                    active = slot;
                }
                push_rtf_char(&mut out, ch);
            }
            if active != 0 // 行末恢复无背景，避免高亮串到下一行。
            {
                out.push_str("\\highlight0 ");
            }
            out.push_str("\\par\n");
            visible_index += 1;
        }
        out.push('}');
        out
    }

    /// 跳到上/下一个匹配并返回 1 基的位置。
    pub fn search_next(&mut self, direction: i32) -> Option<SearchMatch> {
        if self.matches.is_empty() {
            return None;
        }
        let next = next_match_cursor(self.match_cursor, self.matches.len(), direction);
        self.match_cursor = Some(next);
        Some(SearchMatch {
            line_index: (self.matches[next] - self.evicted) as usize,
            position: next + 1,
            count: self.matches.len(),
        })
    }

    /// 计算内存日志下标对应行在 RichEdit 中的 UTF-16 范围。
    pub fn line_range(&self, line_index: usize) -> Option<Range<u32>> {
        let mut start = 0;
        for (index, line) in self.lines.iter().enumerate().filter(|(_, line)| self.is_visible(line)) {
            let length = text::utf16_len(&line.text) + 1;
            if index == line_index {
                return Some(start..start + length);
            }
            start += length;
        }
        None
    }

    /// 返回一行是否通过当前等级和仅匹配条件；MON 永远通过。
    fn is_visible(&self, line: &LogLine) -> bool {
        if line.level == "MON" {
            return true;
        }
        if !self.allowed.contains(line.level) {
            return false;
        }
        !self.only_match || self.search.is_empty() || self.is_match(line)
    }

    /// 返回一行是否命中当前搜索词；空搜索不产生匹配。
    fn is_match(&self, line: &LogLine) -> bool {
        !self.search.is_empty() && line.text.to_lowercase().contains(&self.search)
    }

    /// 过滤条件改变后重新建立可见行数和搜索索引；正常追加不扫描历史。
    fn rebuild_filter(&mut self)
    {
        self.visible_count = self.lines.iter().filter(|line| self.is_visible(line)).count();
        self.matches = self.lines.iter().enumerate()
            .filter(|(_, line)| self.is_visible(line) && self.is_match(line))
            .map(|(index, _)| self.evicted + index as u64)
            .collect();
        self.match_cursor = None;
    }
}

/// 返回等级色在 RTF 颜色表中的下标；未知等级按 RAW 处理。
fn level_index(level: &str) -> usize
{
    match level
    {
        "V" => 1,
        "D" => 2,
        "I" => 3,
        "W" => 4,
        "E" => 5,
        "MON" | "TX" => 7,
        _ => 6,
    }
}

/// 把单个字符写成 RTF 文本，转义控制字符并保留 Unicode 码元。
fn push_rtf_char(out: &mut String, ch: char)
{
    match ch
    {
        '\\' => out.push_str("\\\\"),
        '{' => out.push_str("\\{"),
        '}' => out.push_str("\\}"),
        '\n' | '\r' => out.push_str("\\par "),
        '\t' => out.push_str("\\tab "),
        c if (c as u32) < 0x20 || c == '\u{7f}' =>
        {
            let _ = write!(out, "\\u{}?", c as i32);
        }
        c if c.is_ascii() => out.push(c),
        c =>
        {
            let mut units = [0u16; 2]; // 非 BMP 字符需要两个 UTF-16 码元分别转义。
            for unit in c.encode_utf16(&mut units)
            {
                let _ = write!(out, "\\u{}?", *unit as i16);
            }
        }
    }
}

/// 计算循环式搜索的新下标。
fn next_match_cursor(current: Option<usize>, count: usize, direction: i32) -> usize {
    match (current, direction < 0) {
        (None, false) => 0,
        (None, true) => count - 1,
        (Some(index), false) => (index + 1) % count,
        (Some(0), true) => count - 1,
        (Some(index), true) => index - 1,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_all_python_level_formats() {
        assert_eq!(parse_level("[I][07] boot"), "I");
        assert_eq!(parse_level("W [07] wifi"), "W");
        assert_eq!(parse_level("E (123) at: fail"), "E");
        assert_eq!(parse_level("plain"), "RAW");
        assert_eq!(parse_level("X [07] unknown"), "RAW");
    }

    #[test]
    fn capacity_evicts_old_lines_and_keeps_mon_visible() {
        let mut log = LogBuffer::new(2);
        log.push(LogLine::from_device("I [1] one".into()));
        log.push(LogLine::from_device("E [2] two".into()));
        log.push(LogLine::monitor("tool".into()));
        log.push(LogLine::from_device("I [4] four".into()));
        assert_eq!(log.total(), 2);
        assert_eq!(log.visible_count(), 2);
        assert_eq!(log.evicted(), 2);
    }

    #[test]
    fn search_wraps_and_computes_utf16_ranges() {
        let mut log = LogBuffer::new(10);
        log.set_filter(["I".to_string()].into_iter().collect(), "目标".into(), false);
        log.push(LogLine::from_device("I [1] 😀目标".into()));
        log.push(LogLine::from_device("I [2] none".into()));
        log.push(LogLine::from_device("I [3] 目标".into()));
        assert_eq!(log.search_next(1).unwrap().position, 1);
        assert_eq!(log.search_next(1).unwrap().position, 2);
        assert_eq!(log.search_next(1).unwrap().position, 1);
        assert_eq!(log.search_next(-1).unwrap().position, 2);
    }
    /// 核对空模型不预留十万行，且过滤、数字高亮和历史淘汰各自独立。
    #[test]
    fn lazy_capacity_and_search_survive_rollover()
    {
        let empty = LogBuffer::new(100_000); // 默认容量上限无需在启动时分配行槽。
        assert_eq!(empty.estimated_bytes(), 0);
        let mut log = LogBuffer::new(2); // 小容量强制跨过首行淘汰边界。
        log.set_filter(["I".into()].into_iter().collect(), "needle".into(), true);
        log.set_highlight(0, "other");
        log.push(LogLine::from_device("I [1] other".into()));
        log.push(LogLine::from_device("E [2] needle".into()));
        assert_eq!((log.visible_count(), log.match_count()), (0, 0));
        log.push(LogLine::from_device("I [3] NEEDLE".into()));
        assert_eq!(log.search_next(1).unwrap().line_index, 1);
        log.push(LogLine::monitor("tool".into()));
        assert_eq!(log.search_next(1).unwrap().line_index, 0);
        log.push(LogLine::monitor("new".into()));
        assert_eq!(log.match_count(), 0);
        log.set_filter(["I".into()].into_iter().collect(), "".into(), true);
        log.push(LogLine::from_device("I [6] other".into()));
        assert_eq!(log.visible_count(), 2);
    }

    /// 在真实 RichEdit 中验证中文、emoji、跨行双色、精确选区和环形裁剪。
    #[test]
    fn native_log_keeps_utf16_selection_and_word_backgrounds()
    {
        use windows::Win32::UI::Controls::RichEdit::{CHARFORMAT2W, EM_GETCHARFORMAT, SCF_SELECTION};
        nwg::init().unwrap();
        let mut window = nwg::Window::default(); // 测试专用不可见父窗口。
        nwg::Window::builder().flags(nwg::WindowFlags::MAIN_WINDOW).build(&mut window).unwrap();
        let mut view = nwg::RichTextBox::default(); // 使用产品相同的原生富文本控件。
        nwg::RichTextBox::builder().parent(&window).readonly(true).build(&mut view).unwrap();
        let mut log = LogBuffer::new(3); // 第四行到来时只淘汰首行。
        for line in ["😀a", "xx end", "中 start xx"]
        {
            log.push(LogLine::monitor(line.into()));
        }
        log.set_highlight(0, "xx");
        log.set_highlight(1, "end\n中");
        log.render(&view, None, 0, usize::MAX, false);
        assert_eq!(text::text_length(&view), 21); // RTF 末尾段落符由控件归一化，不再多算一个码元。
        for (range, slot) in [(4..6, 0), (7..10, 1), (11..12, 1), (19..21, 0)]
        {
            view.set_selection(range);
            let mut fmt = CHARFORMAT2W::default(); // 读取选区实际背景，不依赖截图中的像素近似。
            fmt.Base.cbSize = std::mem::size_of_val(&fmt) as u32;
            unsafe { winapi::um::winuser::SendMessageW(view.handle.hwnd().unwrap(), EM_GETCHARFORMAT, SCF_SELECTION as usize, &mut fmt as *mut _ as isize); }
            let rgb = text::highlight_color(slot); // 当前主题给该槽指定的背景色。
            assert_eq!(fmt.crBackColor.0, u32::from_le_bytes([rgb[0],rgb[1],rgb[2],0]));
        }
        view.set_selection(7..12);
        assert_eq!(text::selected_text(&view), "end\n中");
        log.clear_highlights();
        log.render(&view, None, 0, usize::MAX, false);
        let removed = log.push(LogLine::monitor("last".into())); // emoji 占两码元，换行占一码元。
        assert_eq!(removed, 4);
        log.render(&view, Some(3), removed, usize::MAX, false);
        assert_eq!(text::selected_text(&view), "end\n中");
        assert_eq!(log.line_range(0), Some(0..7));
    }

    /// RTF 全量重绘必须保留日志里的反斜杠、花括号和中文 emoji。
    #[test]
    fn rtf_keeps_special_characters()
    {
        nwg::init().unwrap();
        let mut window = nwg::Window::default();
        nwg::Window::builder().flags(nwg::WindowFlags::MAIN_WINDOW).build(&mut window).unwrap();
        let mut view = nwg::RichTextBox::default();
        nwg::RichTextBox::builder().parent(&window).readonly(true).build(&mut view).unwrap();
        let mut log = LogBuffer::new(10);
        log.push(LogLine::monitor("a\\b{c}d".into()));
        log.push(LogLine::monitor("中文😀".into()));
        log.render(&view, None, 0, usize::MAX, false);
        view.set_selection(0..text::text_length(&view));
        assert_eq!(text::selected_text(&view), "a\\b{c}d\n中文😀");
    }

    /// 搜索定位行必须整行铺搜索高亮背景。
    #[test]
    fn search_highlight_marks_current_match_line()
    {
        use windows::Win32::UI::Controls::RichEdit::{CHARFORMAT2W, EM_GETCHARFORMAT, SCF_SELECTION};
        nwg::init().unwrap();
        let mut window = nwg::Window::default();
        nwg::Window::builder().flags(nwg::WindowFlags::MAIN_WINDOW).build(&mut window).unwrap();
        let mut view = nwg::RichTextBox::default();
        nwg::RichTextBox::builder().parent(&window).readonly(true).build(&mut view).unwrap();
        let mut log = LogBuffer::new(10);
        log.set_filter(["I".to_string()].into_iter().collect(), "TX".into(), false);
        log.push(LogLine::from_device("I [1] TX one".into()));
        log.push(LogLine::from_device("I [2] none".into()));
        log.push(LogLine::from_device("I [3] TX two".into()));
        let found = log.search_next(1).unwrap();
        log.render(&view, None, 0, usize::MAX, false);
        let range = log.line_range(found.line_index).unwrap();
        view.set_selection(range.start..range.start + 5);
        let mut fmt = CHARFORMAT2W::default();
        fmt.Base.cbSize = std::mem::size_of_val(&fmt) as u32;
        unsafe { winapi::um::winuser::SendMessageW(view.handle.hwnd().unwrap(), EM_GETCHARFORMAT, SCF_SELECTION as usize, &mut fmt as *mut _ as isize); }
        let rgb = text::highlight_color(0); // 搜索高亮复用第一槽颜色。
        assert_eq!(fmt.crBackColor.0, u32::from_le_bytes([rgb[0], rgb[1], rgb[2], 0]));
    }

}
