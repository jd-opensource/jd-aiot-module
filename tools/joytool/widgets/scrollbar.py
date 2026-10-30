# -*- coding: utf-8 -*-
"""细长扁平滚动条。"""

import tkinter as tk

import theme

THUMB_MIN = 24     # 滑块最小长度（像素）
INSET = 3          # 滑块与轨道两侧的留白（像素）


class SlimScrollbar(tk.Canvas):
    """纵向细滚动条，接口与 tk.Scrollbar 保持一致。

    只支持 set(first, last) 与 command("moveto", 比例) 两个动作，正好覆盖日志视图的
    用法：视图每次重绘后调用 set() 同步位置，用户拖动滑块时通过 command 回调。
    """

    def __init__(self, parent, command=None, width=10):
        """创建滚动条。

        参数：
            parent: 父容器。
            command: 回调，签名为 command("moveto", 比例)。
            width: 滚动条整体宽度（像素）。
        返回：
            无返回值。
        """
        super().__init__(parent, width=width, highlightthickness=0, bd=0,
                         cursor="arrow", takefocus=0)
        theme.paint(self, bg="terminal_bg")
        self._command = command
        self._first = 0.0          # 滑块顶端位置，取值 0 到 1
        self._last = 1.0           # 滑块底端位置，取值 0 到 1
        self._hover = False        # 鼠标是否悬停在滚动条上
        self._grab_offset = 0      # 按下时鼠标相对滑块顶端的偏移（像素）
        self.bind("<Configure>", lambda _event: self._draw())
        self.bind("<Enter>", self._on_enter)
        self.bind("<Leave>", self._on_leave)
        self.bind("<Button-1>", self._on_press)
        self.bind("<B1-Motion>", self._on_drag)

    def set(self, first, last):
        """更新滑块位置与长度。

        参数：
            first: 视口顶端在整个内容中的比例（0 到 1）。
            last: 视口底端在整个内容中的比例（0 到 1）。
        返回：
            无返回值。
        """
        self._first = max(0.0, min(1.0, float(first)))
        self._last = max(self._first, min(1.0, float(last)))
        self._draw()

    def set_command(self, command):
        """替换拖动回调。

        参数：
            command: 回调，签名为 command("moveto", 比例)。
        返回：
            无返回值。
        @note tk.Scrollbar 用 configure(command=...) 挂回调，自绘画布没有这个选项，
              所以「滚动条先建好、回调后接上」的场景（如虚拟日志列表的
              attach_scrollbar）必须走本方法，否则会报 unknown option "-command"。
        """
        self._command = command

    def on_theme(self):
        """主题切换后重绘；颜色每次绘制时现取，无需缓存。"""
        self._draw()

    # ------------------------------------------------------------------ 内部实现
    def _track_height(self):
        """轨道可用高度（像素）。"""
        return max(1, self.winfo_height())

    def _thumb_geometry(self):
        """计算滑块顶端与高度。

        返回：
            (顶端像素, 高度像素) 二元组。
        """
        track = self._track_height()
        span = max(0.0, self._last - self._first)
        height = max(THUMB_MIN, int(track * span))
        height = min(height, track)
        top = int(track * self._first)
        top = max(0, min(top, track - height))
        return top, height

    def _draw(self):
        """重绘轨道与滑块。"""
        self.delete("all")
        width = self.winfo_width()
        track = self._track_height()
        if width <= 1:
            return
        # 轨道取父容器的底色，滑块才显眼：原来轨道用 terminal_bg，和日志/卡片底色几乎
        # 一样，整条滚动条在界面上等于看不见，用户不知道右边还能滚。
        base = theme.get("card")
        parent = self.master
        if parent is not None:
            try:
                base = parent.cget("bg")
            except tk.TclError:
                pass
        tk.Canvas.configure(self, bg=base)
        self.create_rectangle(0, 0, width, track, fill=base, width=0)
        top, height = self._thumb_geometry()
        if self._last - self._first >= 0.999:
            color = theme.get("border")
        elif self._hover:
            color = theme.get("text")
        else:
            color = theme.get("muted")
        self.create_rectangle(INSET, top, max(INSET, width - INSET), top + height,
                              fill=color, width=0)

    def _on_enter(self, _event):
        """鼠标进入时滑块提亮。"""
        self._hover = True
        self._draw()

    def _on_leave(self, _event):
        """鼠标离开时滑块恢复。"""
        self._hover = False
        self._draw()

    def _emit(self, fraction):
        """把比例回调给调用方。"""
        if self._command is not None:
            self._command("moveto", fraction)

    def _on_press(self, event):
        """按下：点在滑块上开始拖动，点在轨道上直接跳到该处。"""
        if self._command is None:
            return
        top, height = self._thumb_geometry()
        if top <= event.y <= top + height:
            self._grab_offset = event.y - top
            return
        self._grab_offset = height // 2
        self._emit(self._clamp((event.y - self._grab_offset) / self._track_height()))

    def _on_drag(self, event):
        """拖动：按鼠标位置换算新的顶端比例。"""
        if self._command is None:
            return
        self._emit(self._clamp((event.y - self._grab_offset) / self._track_height()))

    def _clamp(self, value):
        """把比例限制在滑块能到达的范围内。

        参数：
            value: 期望的顶端比例。
        返回：
            限制后的比例，上限是 1 减去滑块占比。
        """
        limit = max(0.0, 1.0 - (self._last - self._first))
        return max(0.0, min(limit, value))
