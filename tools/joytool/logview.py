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
  selected_text()                          选中行文本 (复制用)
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


class VirtualLogView(tk.Canvas):
    def __init__(self, parent, level_colors=None, mon_color="#c4a6ff",
                 bg="#0d1016", fg="#e7ecf5", select_bg="#253147",
                 hl_bg="#3a3a1f", font=("Consolas", 10), **kw):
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
        self._sel_start = None
        self._sel_end = None
        self._drag_anchor = None
        self._search_matches = []
        self._search_cur = -1
        self._n_vis = 1
        self._dirty = True
        self._after_id = None
        self._resize_after = None
        self._vsb = None

        self.bind("<Configure>", self._on_configure)
        self.bind("<MouseWheel>", self._on_wheel)
        self.bind("<Button-4>", lambda e: self._scroll_lines(-3))
        self.bind("<Button-5>", lambda e: self._scroll_lines(3))
        self.bind("<Button-1>", self._on_press)
        self.bind("<B1-Motion>", self._on_drag)
        self.bind("<ButtonRelease-1>", self._on_release)
        self.bind("<Control-c>", self._copy)
        self.bind("<Control-a>", self._select_all)
        self.bind("<Prior>", lambda e: self._scroll_lines(-self._n_vis))
        self.bind("<Next>", lambda e: self._scroll_lines(self._n_vis))
        self.bind("<Home>", lambda e: self.jump_to_top())
        self.bind("<End>", lambda e: self.jump_to_bottom())

        self._tick()

    # ------------------------------------------------------------------ 数据
    def append(self, level, text):
        self._pending.append((level, text))
        self._dirty = True

    def append_many(self, seq):
        self._pending.extend(seq)
        self._dirty = True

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
        self._sync_scrollbar()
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
        self._sync_scrollbar()
        self._dirty = True
        self._redraw()

    def jump_to_top(self):
        self._top = 0
        self._top_seg = 0
        self._sync_scrollbar()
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
        self._sync_scrollbar()
        self._dirty = True
        self._redraw()

    def attach_scrollbar(self, vsb):
        self._vsb = vsb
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
        self._dirty = True

    def _tick(self):
        try:
            if self._pending:
                self._consume_pending()
            if self._dirty:
                self._redraw()
                self._dirty = False
        finally:
            self._after_id = self.after(TICK_MS, self._tick)

    def _consume_pending(self):
        n = min(len(self._pending), MAX_PER_TICK)
        batch = [self._pending.popleft() for _ in range(n)]
        was_at_bottom = self._autoscroll and self.at_bottom
        start = len(self._levels)
        self._levels.extend(level for level, _ in batch)
        self._texts.extend(text for _, text in batch)
        filt = self._level_filter
        filter_term = self._search_lower if self._search_filter else ""
        for idx, (level, text) in enumerate(batch, start):
            if level != "MON" and filt is not None and level not in filt:
                continue
            if level != "MON" and filter_term and filter_term not in text.lower():
                continue
            self._visible.append(idx)
            if self._search_lower and self._search_lower in text.lower():
                self._search_matches.append(len(self._visible) - 1)
        if was_at_bottom:
            self._top, self._top_seg = self._bottom_position()
        self._sync_scrollbar()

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

    def _line_idx(self, y):
        if y < self._pad_y:
            return -1
        target = (y - self._pad_y) // self._row_h
        for offset, (vis_idx, _seg_idx, _text) in enumerate(
                self._iter_rows(self._n_vis)):
            if offset == target:
                return vis_idx
        return len(self._visible)

    def _redraw(self):
        self.delete("all")
        if not self._visible:
            self._sync_scrollbar()
            return
        self._clamp_top()
        width = max(1, self.winfo_width())
        sel_a, sel_b = self._sel_range()
        cur_vis = (self._search_matches[self._search_cur]
                   if 0 <= self._search_cur < len(self._search_matches) else -1)
        y = self._pad_y
        for vis_idx, _seg_idx, text in self._iter_rows(self._n_vis):
            line_idx = self._visible[vis_idx]
            level = self._levels[line_idx]
            bg = None
            if vis_idx == cur_vis:
                bg = self._hl_bg
            elif sel_a <= vis_idx <= sel_b:
                bg = self._select_bg
            if bg is not None:
                self.create_rectangle(0, y, width, y + self._row_h,
                                      fill=bg, outline="", width=0)
            color = (self._mon_color if level == "MON"
                     else self._level_colors.get(level, self._fg))
            self.create_text(self._pad_x, y, text=text, anchor="nw",
                             fill=color, font=self._font)
            y += self._row_h
        self._sync_scrollbar()

    def _sel_range(self):
        if self._sel_start is None or self._sel_end is None:
            return -1, -2
        return (min(self._sel_start, self._sel_end),
                max(self._sel_start, self._sel_end))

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
        self._sync_scrollbar()
        self._dirty = True
        self._redraw()

    def _on_wheel(self, event):
        self._scroll_lines((-1 if event.delta > 0 else 1) * 3)

    # ------------------------------------------------------------------ 选中 / 复制
    def _on_press(self, event):
        self.focus_set()
        index = self._line_idx(event.y)
        if 0 <= index < len(self._visible):
            self._sel_start = index
            self._sel_end = index
            self._drag_anchor = index
            self._dirty = True
            self._redraw()

    def _on_drag(self, event):
        if self._drag_anchor is None or not self._visible:
            return
        if event.y < self._pad_y:
            index = self._top
        elif event.y >= self.winfo_height() - self._pad_y:
            rows = list(self._iter_rows(self._n_vis))
            index = rows[-1][0] if rows else self._top
        else:
            index = self._line_idx(event.y)
        index = max(0, min(len(self._visible) - 1, index))
        self._sel_start = self._drag_anchor
        self._sel_end = index
        self._dirty = True
        self._redraw()

    def _on_release(self, _event):
        self._drag_anchor = None

    def _select_all(self, _event=None):
        if self._visible:
            self._sel_start = 0
            self._sel_end = len(self._visible) - 1
            self._dirty = True
            self._redraw()
        return "break"

    def selected_text(self):
        if self._sel_start is None or self._sel_end is None:
            return ""
        start, end = self._sel_range()
        if start < 0:
            return ""
        return "\n".join(
            self._texts[self._visible[i]]
            for i in range(start, min(end + 1, len(self._visible)))
        )

    def _copy(self, _event=None):
        text = self.selected_text()
        if text:
            self.clipboard_clear()
            self.clipboard_append(text)
        return "break"
