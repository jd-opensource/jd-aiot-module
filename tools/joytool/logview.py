# -*- coding: utf-8 -*-
"""
VirtualLogView —— Canvas 虚拟日志列表。

核心思路: 数据全量存内存 (百万行), 只把「视口可见行」画到 Canvas。
追加/滚动/过滤都只触达 O(可见行数) 的绘制, 与总行数无关, 百万行不卡。

性能设计:
  - append() 只进 pending 缓冲, 由内部 ~30Hz 的 _tick 批量消化 (每 tick 上限
    MAX_PER_TICK 行), 高频实时日志或一次性灌入百万行都不会冻结主线程。
  - 重绘仅 delete + create_text × 可见行 (~50 行), 单帧 <2ms。
  - 数据用两个平行 list (_levels/_texts): 等级是单字符 (interned), 内存开销小。

对外接口 (serial_page / cloud_page 使用):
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

import tkinter as tk
from tkinter import font as tkfont

MAX_PER_TICK = 4000        # 每帧最多消化的 pending 行数 (灌百万行时分帧, UI 不冻结)
TICK_MS = 30               # 渲染节拍 (~33fps)
ROW_HEIGHT = 18            # 行高 (px)
PAD_X = 8                  # 文本左留白
PAD_Y = 3


class VirtualLogView(tk.Canvas):
    def __init__(self, parent, level_colors=None, mon_color="#c4a6ff",
                 bg="#0d1016", fg="#e7ecf5", select_bg="#253147",
                 hl_bg="#3a3a1f", font=("Consolas", 10), **kw):
        super().__init__(parent, bg=bg, highlightthickness=0, bd=0,
                         cursor="xterm", **kw)
        self._levels = []          # list[str] 单字符等级 (V/D/I/W/E/RAW/MON)
        self._texts = []           # list[str] 每行文本
        self._visible = []         # list[int] 过滤后行号 (指向 _levels/_texts)
        self._pending = []         # 待消化 (level, text)
        self._top = 0              # _visible 顶部索引
        self._font = tkfont.Font(root=self, family=font[0], size=font[1])
        self._char_w = self._font.measure("0")  # 等宽字体: 每字符像素宽
        self._row_h = ROW_HEIGHT
        self._pad_x = PAD_X
        self._pad_y = PAD_Y
        self._autoscroll = True
        self._level_filter = None  # set[str] or None
        self._search_term = ""
        self._search_lower = ""
        self._search_filter = False  # 搜索词是否参与过滤 (仅匹配模式)
        # 颜色
        self._level_colors = level_colors or {}
        self._mon_color = mon_color
        self._fg = fg
        self._select_bg = select_bg
        self._hl_bg = hl_bg
        # 选中区间 (在 _visible 中的行号, 含两端)
        self._sel_start = None
        self._sel_end = None
        self._drag_anchor = None
        # 搜索定位
        self._search_matches = []  # list[int] 行号 (指向 _visible 或 _lines?)
        self._search_cur = -1      # 当前匹配在 _search_matches 中的索引
        # 渲染
        self._n_vis = 0
        self._dirty = True
        self._after_id = None
        self._xoff = 0
        self._hsb = None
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
        self.bind("<Shift-MouseWheel>", self._on_hwheel)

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
        self._pending = []
        self._top = 0
        self._search_matches = []
        self._search_cur = -1
        self._sel_start = self._sel_end = None
        self._dirty = True
        self._redraw()

    def set_level_filter(self, levels):
        """levels: set[str] 允许的等级, None = 全部显示。重建可见索引。"""
        self._level_filter = levels
        self._rebuild_visible()
        self._dirty = True
        self._redraw()

    def set_search(self, term, filter_mode=False):
        """搜索: term 为空取消; filter_mode=True 时过滤只显示匹配行 (仅匹配模式)。"""
        self._search_term = term
        self._search_lower = term.lower()
        self._search_filter = bool(filter_mode and term)
        if self._search_filter:
            self._rebuild_visible()
        self._rebuild_matches()
        self._dirty = True
        self._redraw()

    def search_next(self, direction=1):
        """跳到下一个/上一个搜索匹配。返回 (当前索引, 总数) 或 None。"""
        if not self._search_matches:
            return None
        n = len(self._search_matches)
        self._search_cur = (self._search_cur + direction) % n
        # 滚动到匹配行
        vis_idx = self._search_matches[self._search_cur]
        if vis_idx < self._top or vis_idx >= self._top + self._n_vis:
            self._top = max(0, vis_idx - self._n_vis // 2)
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
        return self._top >= max(0, len(self._visible) - self._n_vis)

    # ------------------------------------------------------------------ 滚动
    def jump_to_bottom(self):
        self._top = max(0, len(self._visible) - self._n_vis)
        self._sync_scrollbar()
        self._dirty = True
        self._redraw()

    def jump_to_top(self):
        self._top = 0
        self._sync_scrollbar()
        self._dirty = True
        self._redraw()

    def scroll_to_fraction(self, frac):
        total = len(self._visible)
        max_top = max(0, total - self._n_vis)
        self._top = int(frac * max_top)
        self._sync_scrollbar()
        self._dirty = True
        self._redraw()

    def attach_scrollbars(self, vsb, hsb):
        """挂接外部滚动条 (ttk.Scrollbar)。"""
        self._vsb = vsb
        self._hsb = hsb
        vsb.configure(command=self._on_vscroll_cmd)
        hsb.configure(command=self._on_hscroll_cmd)
        self._sync_scrollbar()

    # ------------------------------------------------------------------ 内部
    def _on_configure(self, _e):
        h = self.winfo_height()
        self._n_vis = max(1, h // self._row_h + 1)
        self._dirty = True

    def _tick(self):
        """渲染主循环: 消化 pending -> 重绘。上限封顶, 保证灌数据时不冻结。"""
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
        batch = self._pending[:n]
        del self._pending[:n]
        was_at_bottom = self._autoscroll and self.at_bottom
        start = len(self._levels)
        lv = self._levels
        tx = self._texts
        vis = self._visible
        filt = self._level_filter
        term = self._search_lower
        for level, text in batch:
            lv.append(level)
            tx.append(text)
        # 过滤判定一次批量完成 (避免逐行函数调用); MON(工具提示) 始终可见
        filter_term = term if self._search_filter else ""
        idx = start
        for level, text in batch:
            if level != "MON" and filt is not None and level not in filt:
                idx += 1
                continue
            if filter_term and filter_term not in text.lower():
                idx += 1
                continue
            vis.append(idx)
            idx += 1
        if was_at_bottom and len(vis) > self._n_vis:
            self._top = max(0, len(vis) - self._n_vis)
        self._sync_scrollbar()

    def _rebuild_visible(self):
        filt = self._level_filter
        term = self._search_lower if self._search_filter else ""
        if filt is None and not term:
            self._visible = list(range(len(self._levels)))
            return
        lv = self._levels
        tx = self._texts
        vis = []
        ap = vis.append
        for i in range(len(lv)):
            if lv[i] != "MON" and filt is not None and lv[i] not in filt:
                continue
            if term and term not in tx[i].lower():
                continue
            ap(i)
        self._visible = vis
        self._top = 0

    def _rebuild_matches(self):
        term = self._search_lower
        if not term:
            self._search_matches = []
            self._search_cur = -1
            return
        # 匹配列表在 _visible 坐标系 (便于跳转)
        tx = self._texts
        self._search_matches = [vi for vi, li in enumerate(self._visible)
                                if term in tx[li].lower()]
        self._search_cur = -1

    def _line_idx(self, y):
        return self._top + (y - self._pad_y) // self._row_h

    def _redraw(self):
        self.delete("all")
        c = self._level_colors
        fg = self._fg
        total = len(self._visible)
        if total == 0:
            return
        max_top = max(0, total - self._n_vis)
        if self._top > max_top:
            self._top = max_top
        w = self.winfo_width()
        if w <= 1:
            w = 800
        # 选中行区间 (在 _visible 坐标系)
        sel_a, sel_b = self._sel_range()
        # 当前搜索匹配行号 (在 _visible 坐标系)
        cur_vis = self._search_matches[self._search_cur] if 0 <= self._search_cur < len(self._search_matches) else -1
        y = self._pad_y
        x = self._pad_x - self._xoff
        for i in range(self._top, min(total, self._top + self._n_vis)):
            line_idx = self._visible[i]
            level = self._levels[line_idx]
            text = self._texts[line_idx]
            bg = None
            if i == cur_vis:
                bg = self._hl_bg
            elif sel_a <= i <= sel_b:
                bg = self._select_bg
            if bg is not None:
                self.create_rectangle(0, y, w, y + self._row_h, fill=bg,
                                      outline="", width=0)
            color = self._mon_color if level == "MON" else c.get(level, fg)
            self.create_text(x, y, text=text, anchor="nw", fill=color,
                             font=self._font)
            y += self._row_h
        self._sync_scrollbar()
        self._update_hscroll()

    def _sel_range(self):
        if self._sel_start is None or self._sel_end is None:
            return -1, -2
        a, b = self._sel_start, self._sel_end
        return min(a, b), max(a, b)

    def _sync_scrollbar(self):
        if self._vsb is None:
            return
        total = len(self._visible)
        vis = self._n_vis
        if total <= vis:
            self._vsb.set(0.0, 1.0)
        else:
            first = self._top / total
            last = min(1.0, (self._top + vis) / total)
            self._vsb.set(first, last)

    def _update_hscroll(self):
        if self._hsb is None:
            return
        w = self.winfo_width()
        # 等宽字体: 用字符数×字符宽估算内容宽 (免逐行 font.measure 的 Tcl 调用)
        cw = self._char_w
        maxw = 0
        total = len(self._visible)
        for i in range(self._top, min(total, self._top + self._n_vis)):
            maxw = max(maxw, len(self._texts[self._visible[i]]) * cw)
        maxw += self._pad_x * 2
        if maxw <= w:
            self._xoff = 0
            self._hsb.set(0.0, 1.0)
        else:
            self._hsb.set(self._xoff / maxw, (self._xoff + w) / maxw)

    def _on_vscroll_cmd(self, cmd, *args):
        total = len(self._visible)
        if cmd == "moveto":
            self.scroll_to_fraction(float(args[0]))
        elif cmd == "scroll":
            n = int(args[0])
            if args[1] == "units":
                self._scroll_lines(n)
            else:
                self._scroll_lines(n * self._n_vis)

    def _on_hscroll_cmd(self, cmd, *args):
        maxw = self._content_width()
        w = self.winfo_width()
        span = max(0, maxw - w)
        if cmd == "moveto":
            self._xoff = int(float(args[0]) * span)
        elif cmd == "scroll":
            self._xoff += int(args[0]) * 40
        self._xoff = max(0, min(self._xoff, span))
        self._dirty = True
        self._redraw()

    def _content_width(self):
        cw = self._char_w
        maxw = 0
        total = len(self._visible)
        for i in range(self._top, min(total, self._top + self._n_vis)):
            maxw = max(maxw, len(self._texts[self._visible[i]]) * cw)
        return maxw + self._pad_x * 2

    def _scroll_lines(self, n):
        total = len(self._visible)
        max_top = max(0, total - self._n_vis)
        self._top = max(0, min(max_top, self._top + n))
        self._sync_scrollbar()
        self._dirty = True
        self._redraw()

    def _on_wheel(self, e):
        delta = -1 if e.delta > 0 else 1
        # 大步幅: 一次滚 3 行, 长时间滚动手感一致
        self._scroll_lines(delta * 3)

    def _on_hwheel(self, e):
        self._xoff += (4 if e.delta > 0 else -4) * 4
        self._xoff = max(0, self._xoff)
        self._dirty = True
        self._redraw()

    # ------------------------------------------------------------------ 选中 / 复制
    def _on_press(self, e):
        self.focus_set()
        i = self._line_idx(e.y)
        total = len(self._visible)
        if 0 <= i < total:
            self._sel_start = i
            self._sel_end = i
            self._drag_anchor = i
            self._dirty = True
            self._redraw()

    def _on_drag(self, e):
        if self._drag_anchor is None:
            return
        i = self._line_idx(e.y)
        total = len(self._visible)
        i = max(0, min(total - 1, i))
        self._sel_start = self._drag_anchor
        self._sel_end = i
        self._dirty = True
        self._redraw()

    def _on_release(self, _e):
        self._drag_anchor = None

    def _select_all(self, _e=None):
        total = len(self._visible)
        if total:
            self._sel_start = 0
            self._sel_end = total - 1
            self._dirty = True
            self._redraw()
        return "break"

    def selected_text(self):
        if self._sel_start is None or self._sel_end is None:
            return ""
        a, b = self._sel_range()
        if a < 0:
            return ""
        parts = []
        for i in range(a, b + 1):
            if i < len(self._visible):
                parts.append(self._texts[self._visible[i]])
        return "\n".join(parts)

    def _copy(self, _e=None):
        txt = self.selected_text()
        if txt:
            self.clipboard_clear()
            self.clipboard_append(txt)
        return "break"
