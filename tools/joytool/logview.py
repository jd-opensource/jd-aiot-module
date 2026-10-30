# -*- coding: utf-8 -*-
"""
VirtualLogView —— Canvas 虚拟日志列表。

数据全量存内存，只绘制视口内的折行段。原始日志始终按逻辑行保存，
选择、搜索和复制不会受屏幕折行影响。

性能设计:
  - append() 只进 pending 缓冲，由内部 ~30Hz 的 _tick 批量消化。
  - 折行只计算当前视口附近的逻辑行，并使用有界 LRU 缓存。
  - 重绘仅 delete + create_text × 可见行，与日志总量无关。

对外接口 (serial_page 使用):
  append(level, text) / append_many(seq)   追加
  clear()                                  清空
  set_level_filter(set_or_None)            等级过滤 (None = 全显)
  set_search(term)                         搜索过滤/高亮 (term 为空则取消)
  jump_to_bottom() / jump_to_top()         跳转
  selected_text()                          选中文字 (复制用)
  clear_highlights()                       清空 1~9 自定义高亮
  total / visible_count                    统计
  set_colors(level_colors, mon_color, bg, fg, select_bg, hl_bg)  主题切换
  set_autoscroll(bool)                     自动跟随
"""

from collections import OrderedDict, deque
import tkinter as tk
from tkinter import font as tkfont

MAX_PER_TICK = 4000        # 每帧最多消化的 pending 行数
TICK_MS = 30               # 渲染节拍 (~33fps)
ROW_HEIGHT = 18            # 最小行高 (px)
WRAP_CACHE_SIZE = 2048     # 仅缓存近期访问行
PAD_X = 8
PAD_Y = 3
DEFAULT_HIGHLIGHT_COLORS = {
    1: "#ffd54f", 2: "#4dd0e1", 3: "#81c784", 4: "#ffb74d", 5: "#f48fb1",
    6: "#b39ddb", 7: "#e57373", 8: "#dce775", 9: "#64b5f6",
}


class VirtualLogView(tk.Canvas):
    def __init__(self, parent, level_colors=None, mon_color="#c4a6ff",
                 bg="#0d1016", fg="#e7ecf5", select_bg="#253147",
                 hl_bg="#3a3a1f", highlight_colors=None, highlight_fg="#000000",
                 font=("Consolas", 10), **kw):
        super().__init__(parent, bg=bg, highlightthickness=0, bd=0,
                         cursor="xterm", **kw)
        self._levels = []          # list[str] 日志等级
        self._texts = []           # list[str] 原始逻辑行
        self._visible = []         # list[int] 过滤后逻辑行号
        self._pending = deque()    # 待消化 (level, text)
        self._top = 0              # _visible 顶部逻辑行索引
        self._top_seg = 0          # 顶部逻辑行内的折行段索引
        self._font = tkfont.Font(root=self, family=font[0], size=font[1])
        self._row_h = max(ROW_HEIGHT, self._font.metrics("linespace"))
        self._pad_x = PAD_X
        self._pad_y = PAD_Y
        self._wrap_width = 1
        self._wrap_cache = OrderedDict()
        self._glyph_widths = {}
        self._autoscroll = True
        self._level_filter = None
        self._search_term = ""
        self._search_lower = ""
        self._search_filter = False
        self._level_colors = level_colors or {}
        self._mon_color = mon_color
        self._fg = fg
        self._select_bg = select_bg
        self._hl_bg = hl_bg
        self._highlight_colors = highlight_colors or DEFAULT_HIGHLIGHT_COLORS.copy()
        self._highlight_fg = highlight_fg
        self._highlight_terms = {}
        self._sel_start = None       # (visible line index, character offset)
        self._sel_end = None
        self._drag_anchor = None
        self._search_matches = []
        self._search_cur = -1
        self._n_vis = 1
        # 初始就要画一次：这里直接标脏，不能走 _invalidate（它要排 after 任务，
        # 而 _after_id 在下一行才初始化）。
        self._dirty = True
        self._after_id = None
        self._resize_after = None
        self._vsb = None

        self.bind("<Configure>", self._on_configure)
        self.bind("<MouseWheel>", self._on_wheel)
        self.bind("<Button-4>", lambda e: self._scroll_lines(-3))
        self.bind("<Button-5>", lambda e: self._scroll_lines(3))
        self.bind("<Button-1>", self._on_press)
        self.bind("<Double-Button-1>", self._on_double_click)
        self.bind("<B1-Motion>", self._on_drag)
        self.bind("<ButtonRelease-1>", self._on_release)
        self.bind("<Control-c>", self._copy)
        self.bind("<Control-a>", self._select_all)
        for slot in range(1, 10):
            self.bind(f"<Key-{slot}>", lambda e, s=slot: self._on_highlight_key(s))
            self.bind(f"<KP_{slot}>", lambda e, s=slot: self._on_highlight_key(s))
        self.bind("<Key-0>", lambda e: self.clear_highlights())
        self.bind("<KP_0>", lambda e: self.clear_highlights())
        self.bind("<Prior>", lambda e: self._scroll_lines(-self._n_vis))
        self.bind("<Next>", lambda e: self._scroll_lines(self._n_vis))
        self.bind("<Home>", lambda e: self.jump_to_top())
        self.bind("<End>", lambda e: self.jump_to_bottom())

        self._tick()

    # ------------------------------------------------------------------ 数据
    def append(self, level, text):
        """追加一行（只进缓冲，由渲染节拍批量消化）。

        参数：
            level: 等级字母（V/D/I/W/E/RAW/MON）。
            text: 原始逻辑行。
        返回：
            无返回值。
        """
        self._pending.append((level, text))
        self._invalidate()

    def append_many(self, seq):
        """批量追加行。

        参数：
            seq: [(等级, 文本)] 序列。
        返回：
            无返回值。
        """
        self._pending.extend(seq)
        self._invalidate()

    def clear(self):
        self._levels = []
        self._texts = []
        self._visible = []
        self._pending.clear()
        self._top = 0
        self._top_seg = 0
        self._wrap_cache.clear()
        self._search_matches = []
        self._search_cur = -1
        self._sel_start = self._sel_end = None
        self._dirty = True
        self._redraw()

    def set_level_filter(self, levels):
        self.set_filter(levels, self._search_term, self._search_filter)

    def set_search(self, term, filter_mode=False):
        self.set_filter(self._level_filter, term, filter_mode)

    def set_filter(self, levels, term, filter_mode=False):
        search_lower = term.lower()
        search_filter = bool(filter_mode and term)
        old_filter_term = self._search_lower if self._search_filter else ""
        new_filter_term = search_lower if search_filter else ""
        rebuild_visible = (levels != self._level_filter
                           or old_filter_term != new_filter_term)
        was_at_bottom = rebuild_visible and self._autoscroll and self.at_bottom
        self._level_filter = levels
        self._search_term = term
        self._search_lower = search_lower
        self._search_filter = search_filter
        if rebuild_visible:
            self._rebuild_visible()
        self._rebuild_matches()
        if was_at_bottom:
            self._top, self._top_seg = self._bottom_position()
        self._dirty = True
        self._redraw()

    def search_next(self, direction=1):
        if not self._search_matches:
            return None
        n = len(self._search_matches)
        self._search_cur = (self._search_cur + direction) % n
        vis_idx = self._search_matches[self._search_cur]
        line_idx = self._visible[vis_idx]
        match_pos = self._texts[line_idx].lower().find(self._search_lower)
        seg_idx = self._segment_for_offset(vis_idx, match_pos)
        self._top, self._top_seg = self._move_position(
            vis_idx, seg_idx, -(self._n_vis // 2))
        self._clamp_top()
        self._dirty = True
        self._redraw()
        return self._search_cur, n

    @property
    def match_count(self):
        return len(self._search_matches)

    @property
    def match_pos(self):
        return self._search_cur + 1 if self._search_cur >= 0 else 0

    def set_autoscroll(self, on):
        self._autoscroll = on
        if on:
            self.jump_to_bottom()

    def set_colors(self, level_colors=None, mon_color=None, bg=None, fg=None,
                   select_bg=None, hl_bg=None):
        if level_colors is not None:
            self._level_colors = level_colors
        if mon_color is not None:
            self._mon_color = mon_color
        if bg is not None:
            self.configure(bg=bg)
        if fg is not None:
            self._fg = fg
        if select_bg is not None:
            self._select_bg = select_bg
        if hl_bg is not None:
            self._hl_bg = hl_bg
        self._dirty = True
        self._redraw()

    # ------------------------------------------------------------------ 统计
    @property
    def total(self):
        return len(self._levels)

    @property
    def visible_count(self):
        return len(self._visible)

    @property
    def at_bottom(self):
        if not self._visible:
            return True
        return (self._top, self._top_seg) == self._bottom_position()

    # ------------------------------------------------------------------ 滚动
    def jump_to_bottom(self):
        self._top, self._top_seg = self._bottom_position()
        self._dirty = True
        self._redraw()

    def jump_to_top(self):
        self._top = 0
        self._top_seg = 0
        self._dirty = True
        self._redraw()

    def scroll_to_fraction(self, frac):
        total = len(self._visible)
        if total == 0 or frac <= 0:
            self.jump_to_top()
            return
        if frac >= 1:
            self.jump_to_bottom()
            return
        scaled = frac * total
        vis_idx = min(total - 1, int(scaled))
        segments = self._segments_at(vis_idx)
        seg_idx = min(len(segments) - 1,
                      int((scaled - vis_idx) * len(segments)))
        self._top, self._top_seg = vis_idx, seg_idx
        self._clamp_top()
        self._dirty = True
        self._redraw()

    def attach_scrollbar(self, vsb):
        """把外部滚动条接上来。

        参数：
            vsb: 滚动条控件，需要提供 set(first, last)；回调通过 set_command()
                 或 configure(command=) 挂上。
        返回：
            无返回值。自绘细滚动条没有 command 选项，只能走 set_command。
        """
        self._vsb = vsb
        setter = getattr(vsb, "set_command", None)
        if callable(setter):
            setter(self._on_vscroll_cmd)
        else:
            vsb.configure(command=self._on_vscroll_cmd)
        self._sync_scrollbar()

    # ------------------------------------------------------------------ 折行
    def _segments_at(self, vis_idx):
        line_idx = self._visible[vis_idx]
        cached = self._wrap_cache.pop(line_idx, None)
        if cached is not None:
            self._wrap_cache[line_idx] = cached
            return cached
        segments = self._wrap_text(self._texts[line_idx])
        self._wrap_cache[line_idx] = segments
        if len(self._wrap_cache) > WRAP_CACHE_SIZE:
            self._wrap_cache.popitem(last=False)
        return segments

    def _segment_for_offset(self, vis_idx, offset):
        if offset <= 0:
            return 0
        consumed = 0
        segments = self._segments_at(vis_idx)
        for seg_idx, segment in enumerate(segments):
            consumed += len(segment)
            if offset < consumed:
                return seg_idx
        return len(segments) - 1

    def _wrap_text(self, text):
        limit = self._wrap_width
        result = []
        for part in text.split("\n"):
            if not part:
                result.append("")
                continue
            start = 0
            width = 0
            for pos, ch in enumerate(part):
                char_width = self._glyph_widths.get(ch)
                if char_width is None:
                    measured = "    " if ch == "\t" else ch
                    char_width = max(0, self._font.measure(measured))
                    self._glyph_widths[ch] = char_width
                if pos > start and width + char_width > limit:
                    result.append(part[start:pos])
                    start = pos
                    width = 0
                width += char_width
            result.append(part[start:])
        return tuple(result) or ("",)

    def _move_position(self, vis_idx, seg_idx, delta):
        total = len(self._visible)
        if total == 0:
            return 0, 0
        vis_idx = max(0, min(total - 1, vis_idx))
        seg_idx = max(0, min(len(self._segments_at(vis_idx)) - 1, seg_idx))
        if delta > 0:
            remaining = delta
            while remaining:
                seg_count = len(self._segments_at(vis_idx))
                to_next_line = seg_count - seg_idx
                if vis_idx == total - 1 and remaining >= to_next_line:
                    return vis_idx, seg_count - 1
                if remaining < to_next_line:
                    return vis_idx, seg_idx + remaining
                remaining -= to_next_line
                vis_idx += 1
                seg_idx = 0
        elif delta < 0:
            remaining = -delta
            while remaining:
                if remaining <= seg_idx:
                    return vis_idx, seg_idx - remaining
                if vis_idx == 0:
                    return 0, 0
                remaining -= seg_idx + 1
                vis_idx -= 1
                seg_idx = len(self._segments_at(vis_idx)) - 1
        return vis_idx, seg_idx

    def _bottom_position(self):
        if not self._visible:
            return 0, 0
        last = len(self._visible) - 1
        last_seg = len(self._segments_at(last)) - 1
        return self._move_position(last, last_seg, -(self._n_vis - 1))

    def _clamp_top(self):
        if not self._visible:
            self._top = self._top_seg = 0
            return
        self._top = max(0, min(len(self._visible) - 1, self._top))
        self._top_seg = max(0, min(len(self._segments_at(self._top)) - 1,
                                   self._top_seg))
        bottom = self._bottom_position()
        if (self._top, self._top_seg) > bottom:
            self._top, self._top_seg = bottom

    def _iter_rows(self, limit=None):
        total = len(self._visible)
        if total == 0:
            return
        vis_idx, seg_idx = self._top, self._top_seg
        count = 0
        while vis_idx < total and (limit is None or count < limit):
            segments = self._segments_at(vis_idx)
            yield vis_idx, seg_idx, segments[seg_idx]
            count += 1
            seg_idx += 1
            if seg_idx >= len(segments):
                vis_idx += 1
                seg_idx = 0

    # ------------------------------------------------------------------ 内部
    def _on_configure(self, event):
        new_width = max(1, event.width - self._pad_x * 2)
        new_height = event.height
        if self._resize_after is not None:
            self.after_cancel(self._resize_after)
        self._resize_after = self.after(
            40, lambda w=new_width, h=new_height: self._apply_resize(w, h))

    def _apply_resize(self, new_width, new_height):
        self._resize_after = None
        was_at_bottom = self._autoscroll and self.at_bottom
        old_offset = 0
        if self._visible and self._top < len(self._visible):
            old_offset = sum(len(s) for s in self._segments_at(self._top)[:self._top_seg])

        if new_width != self._wrap_width:
            self._wrap_width = new_width
            self._wrap_cache.clear()
            if self._visible and not was_at_bottom:
                self._top_seg = self._segment_for_offset(self._top, old_offset)

        usable_h = max(0, new_height - self._pad_y * 2)
        self._n_vis = max(1, usable_h // self._row_h)
        if was_at_bottom:
            self._top, self._top_seg = self._bottom_position()
        else:
            self._clamp_top()
        self._invalidate()

    def _schedule(self):
        """确保有一拍渲染任务在排队（幂等）。

        返回：
            无返回值。空闲时不再每 30ms 醒一次：只有真的有新数据或需要重绘时才排队，
            没活时渲染节拍自然停下。
        """
        if self._after_id is None:
            self._after_id = self.after(TICK_MS, self._tick)

    def _invalidate(self):
        """标记需要重绘并排上一拍任务。

        返回：
            无返回值。给「改了状态、但不必同帧立刻画」的路径用。
        """
        self._dirty = True
        self._schedule()

    def _tick(self):
        """渲染节拍：消化积压 + 必要时重绘，还有活才继续排下一拍。"""
        self._after_id = None
        try:
            if self._pending:
                self._consume_pending()
            if self._dirty:
                self._redraw()
        finally:
            # 业务条件：只有还有积压或还需要重绘时才排下一拍，空闲时停摆。
            if self._pending or self._dirty:
                self._schedule()

    def destroy(self):
        """销毁前取消排队中的渲染任务，避免留下孤儿 after 回调。

        返回：
            无返回值。
        """
        if self._after_id is not None:
            try:
                self.after_cancel(self._after_id)
            except tk.TclError:
                pass
            self._after_id = None
        super().destroy()

    def _consume_pending(self):
        """把缓冲里的行搬进内存，并按等级/搜索词更新可见集合。

        返回：
            无返回值。滚动条交给随后的 _redraw 统一同步，这里不再重复算一遍。
        """
        n = min(len(self._pending), MAX_PER_TICK)
        batch = [self._pending.popleft() for _ in range(n)]
        follow_bottom = self._autoscroll
        start = len(self._levels)
        self._levels.extend(level for level, _ in batch)
        self._texts.extend(text for _, text in batch)
        filt = self._level_filter
        filter_term = self._search_lower if self._search_filter else ""
        term = self._search_lower
        for idx, (level, text) in enumerate(batch, start):
            # 业务条件：MON 是工具自身提示，永远显示、不参与等级与搜索过滤。
            if level == "MON":
                self._visible.append(idx)
                continue
            if filt is not None and level not in filt:
                continue
            # 业务条件：只有确实要按搜索词过滤或统计时才做小写转换，
            # 普通刷日志（没开搜索）不为此多分配一次字符串。
            if filter_term or term:
                lowered = text.lower()
                if filter_term and filter_term not in lowered:
                    continue
                if term and term in lowered:
                    self._search_matches.append(len(self._visible))
            self._visible.append(idx)
        if follow_bottom:
            self._top, self._top_seg = self._bottom_position()

    def _rebuild_visible(self):
        filt = self._level_filter
        term = self._search_lower if self._search_filter else ""
        if filt is None and not term:
            self._visible = list(range(len(self._levels)))
        else:
            self._visible = [
                i for i, level in enumerate(self._levels)
                if level == "MON" or (
                    (filt is None or level in filt)
                    and (not term or term in self._texts[i].lower()))
            ]
        self._top = 0
        self._top_seg = 0
        self._sel_start = self._sel_end = None

    def _rebuild_matches(self):
        term = self._search_lower
        if not term:
            self._search_matches = []
            self._search_cur = -1
            return
        self._search_matches = [
            vi for vi, line_idx in enumerate(self._visible)
            if term in self._texts[line_idx].lower()
        ]
        self._search_cur = -1

    def _segment_start(self, vis_idx, seg_idx):
        """Return the source-text offset of a wrapped segment, including embedded newlines."""
        text = self._texts[self._visible[vis_idx]]
        offset = 0
        for segment in self._segments_at(vis_idx)[:seg_idx]:
            offset += len(segment)
            if offset < len(text) and text[offset] == "\n":
                offset += 1
        return offset

    def _glyph_width(self, ch):
        width = self._glyph_widths.get(ch)
        if width is None:
            width = max(0, self._font.measure("    " if ch == "\t" else ch))
            self._glyph_widths[ch] = width
        return width

    def _prefix_widths(self, text):
        widths = [0]
        total = 0
        for ch in text:
            total += self._glyph_width(ch)
            widths.append(total)
        return widths

    @staticmethod
    def _display_text(text):
        return text.replace("\t", "    ")

    def _multiline_term_span(self, vis_idx, term):
        parts = term.split("\n")
        current = self._texts[self._visible[vis_idx]]
        for part_idx, part in enumerate(parts):
            first_vis = vis_idx - part_idx
            if first_vis < 0 or first_vis + len(parts) > len(self._visible):
                continue
            lines = [self._texts[self._visible[first_vis + i]] for i in range(len(parts))]
            if not lines[0].endswith(parts[0]) or not lines[-1].startswith(parts[-1]):
                continue
            if any(lines[i] != parts[i] for i in range(1, len(parts) - 1)):
                continue
            if part_idx == 0:
                return len(current) - len(part), len(current)
            if part_idx == len(parts) - 1:
                return 0, len(part)
            return 0, len(current)
        return None

    def _highlight_spans(self, vis_idx, start, end):
        """Return (slot, start, end) matches intersecting one wrapped segment."""
        text = self._texts[self._visible[vis_idx]]
        spans = []
        for slot, term in self._highlight_terms.items():
            if "\n" in term:
                span = self._multiline_term_span(vis_idx, term)
                if span and span[0] < end and span[1] > start:
                    spans.append((slot, max(start, span[0]), min(end, span[1])))
                continue
            pos = 0
            while term:
                pos = text.find(term, pos)
                if pos < 0:
                    break
                match_end = pos + len(term)
                if pos < end and match_end > start:
                    spans.append((slot, max(start, pos), min(end, match_end)))
                pos = match_end
        return spans

    def _selection_span(self, vis_idx, start, end):
        if self._sel_start is None or self._sel_end is None:
            return None
        first, last = sorted((self._sel_start, self._sel_end))
        if first == last or not first[0] <= vis_idx <= last[0]:
            return None
        sel_start = first[1] if vis_idx == first[0] else 0
        sel_end = last[1] if vis_idx == last[0] else len(self._texts[self._visible[vis_idx]])
        left, right = max(start, sel_start), min(end, sel_end)
        return (left, right) if left < right else None

    def _redraw(self):
        self.delete("all")
        # 画完立刻清脏标记：原来留给下一拍再画一次，等于每次数据更新都白画两遍。
        self._dirty = False
        if not self._visible:
            self._sync_scrollbar()
            return
        self._clamp_top()
        cur_vis = (self._search_matches[self._search_cur]
                   if 0 <= self._search_cur < len(self._search_matches) else -1)
        y = self._pad_y
        for vis_idx, seg_idx, text in self._iter_rows(self._n_vis):
            line_idx = self._visible[vis_idx]
            line_text = self._texts[line_idx]
            level = self._levels[line_idx]
            seg_start = self._segment_start(vis_idx, seg_idx)
            seg_end = seg_start + len(text)

            if vis_idx == cur_vis:
                self.create_rectangle(0, y, self.winfo_width(), y + self._row_h,
                                      fill=self._hl_bg, outline="", width=0)

            highlight_spans = self._highlight_spans(vis_idx, seg_start, seg_end)
            selection = self._selection_span(vis_idx, seg_start, seg_end)
            widths = self._prefix_widths(text) if highlight_spans or selection else None
            for slot, start, end in highlight_spans:
                x1 = self._pad_x + widths[start - seg_start]
                x2 = self._pad_x + widths[end - seg_start]
                self.create_rectangle(x1, y, x2, y + self._row_h,
                                      fill=self._highlight_colors[slot], outline="", width=0)

            if selection:
                start, end = selection
                x1 = self._pad_x + widths[start - seg_start]
                x2 = self._pad_x + widths[end - seg_start]
                self.create_rectangle(x1, y, x2, y + self._row_h,
                                      fill=self._select_bg, outline="", width=0)

            color = (self._mon_color if level == "MON"
                     else self._level_colors.get(level, self._fg))
            self.create_text(self._pad_x, y, text=self._display_text(text), anchor="nw",
                             fill=color, font=self._font)
            for _slot, start, end in highlight_spans:
                x = self._pad_x + widths[start - seg_start]
                self.create_text(x, y, text=self._display_text(line_text[start:end]), anchor="nw",
                                 fill=self._highlight_fg, font=self._font)
            y += self._row_h
        self._sync_scrollbar()

    def _sel_range(self):
        if self._sel_start is None or self._sel_end is None:
            return None
        return tuple(sorted((self._sel_start, self._sel_end)))

    def _sync_scrollbar(self):
        if self._vsb is None:
            return
        total = len(self._visible)
        rows = list(self._iter_rows(self._n_vis)) if total else []
        if not rows:
            self._vsb.set(0.0, 1.0)
            return
        first_idx, first_seg, _ = rows[0]
        last_idx, last_seg, _ = rows[-1]
        first_count = len(self._segments_at(first_idx))
        last_count = len(self._segments_at(last_idx))
        first = (first_idx + first_seg / first_count) / total
        last = (last_idx + (last_seg + 1) / last_count) / total
        self._vsb.set(first, min(1.0, last))

    def _on_vscroll_cmd(self, cmd, *args):
        if cmd == "moveto":
            self.scroll_to_fraction(float(args[0]))
        elif cmd == "scroll":
            amount = int(args[0])
            if args[1] == "units":
                self._scroll_lines(amount)
            else:
                self._scroll_lines(amount * self._n_vis)

    def _scroll_lines(self, amount):
        if not self._visible:
            return
        new_pos = self._move_position(self._top, self._top_seg, amount)
        bottom = self._bottom_position()
        self._top, self._top_seg = min(new_pos, bottom)
        self._dirty = True
        self._redraw()

    def _on_wheel(self, event):
        self._scroll_lines((-1 if event.delta > 0 else 1) * 3)

    # ------------------------------------------------------------------ 选中 / 复制 / 高亮
    def _position_at(self, x, y, character=False):
        """Map canvas coordinates to (visible line index, character offset)."""
        if not self._visible:
            return None
        target = max(0, (y - self._pad_y) // self._row_h)
        rows = list(self._iter_rows(self._n_vis))
        if not rows:
            return None
        vis_idx, seg_idx, segment = rows[min(target, len(rows) - 1)]
        seg_start = self._segment_start(vis_idx, seg_idx)
        rel_x = max(0, x - self._pad_x)
        width = 0
        for offset, ch in enumerate(segment):
            char_width = self._glyph_width(ch)
            boundary = width + (char_width if character else char_width / 2)
            if rel_x < boundary:
                return vis_idx, seg_start + offset
            width += char_width
        return vis_idx, seg_start + len(segment)

    def _on_press(self, event):
        self.focus_set()
        position = self._position_at(event.x, event.y)
        if position is not None:
            self._sel_start = position
            self._sel_end = position
            self._drag_anchor = position
            self._dirty = True
            self._redraw()

    def _on_double_click(self, event):
        position = self._position_at(event.x, event.y, character=True)
        if position is None:
            return "break"
        vis_idx, offset = position
        text = self._texts[self._visible[vis_idx]]
        if not text:
            return "break"
        offset = min(offset, len(text) - 1)
        if text[offset].isalnum() or text[offset] == "_":
            start = offset
            end = offset + 1
            while start > 0 and (text[start - 1].isalnum() or text[start - 1] == "_"):
                start -= 1
            while end < len(text) and (text[end].isalnum() or text[end] == "_"):
                end += 1
        else:
            start, end = offset, offset + 1
        self._sel_start = (vis_idx, start)
        self._sel_end = (vis_idx, end)
        self._drag_anchor = None
        self._dirty = True
        self._redraw()
        return "break"

    def _on_drag(self, event):
        if self._drag_anchor is None or not self._visible:
            return
        if event.y < self._pad_y:
            position = (self._top, 0)
        elif event.y >= self.winfo_height() - self._pad_y:
            rows = list(self._iter_rows(self._n_vis))
            vis_idx = rows[-1][0] if rows else self._top
            position = (vis_idx, len(self._texts[self._visible[vis_idx]]))
        else:
            position = self._position_at(event.x, event.y)
        if position is None:
            return
        self._sel_start = self._drag_anchor
        self._sel_end = position
        self._dirty = True
        self._redraw()

    def _on_release(self, _event):
        self._drag_anchor = None

    def _select_all(self, _event=None):
        if self._visible:
            last = len(self._visible) - 1
            self._sel_start = (0, 0)
            self._sel_end = (last, len(self._texts[self._visible[last]]))
            self._dirty = True
            self._redraw()
        return "break"

    def selected_text(self):
        selection = self._sel_range()
        if selection is None:
            return ""
        (start_line, start_col), (end_line, end_col) = selection
        if (start_line, start_col) == (end_line, end_col):
            return ""
        parts = []
        for vis_idx in range(start_line, end_line + 1):
            text = self._texts[self._visible[vis_idx]]
            left = start_col if vis_idx == start_line else 0
            right = end_col if vis_idx == end_line else len(text)
            parts.append(text[left:right])
        return "\n".join(parts)

    @property
    def highlight_terms(self):
        return dict(self._highlight_terms)

    def _on_highlight_key(self, slot):
        """Assign selected text to a color slot; pressing it again toggles that slot off."""
        selected = self.selected_text()
        if selected.strip():
            if self._highlight_terms.get(slot) == selected:
                self._highlight_terms.pop(slot, None)
            else:
                self._highlight_terms[slot] = selected
        else:
            self._highlight_terms.pop(slot, None)
        self._dirty = True
        self._redraw()
        return "break"

    def clear_highlights(self):
        self._highlight_terms.clear()
        self._dirty = True
        self._redraw()
        return "break"

    def _copy(self, _event=None):
        text = self.selected_text()
        if text:
            self.clipboard_clear()
            self.clipboard_append(text)
        return "break"
