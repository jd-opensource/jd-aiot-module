# -*- coding: utf-8 -*-
"""可纵向滚动的容器：内容放不下时出现滚动条，放得下时滚动条自动收起。"""

import tkinter as tk

import theme
from .scrollbar import SlimScrollbar

WHEEL_STEP = 20        # 滚轮滚动一个单位的像素数（与画布的 yscrollincrement 一致）


class ScrollFrame(tk.Frame):
    """把内容放进 self.body，内容超高时可以纵向滚动。

    用法：
        scroller = ScrollFrame(parent)
        scroller.pack(fill=tk.BOTH, expand=True)
        ... 往 scroller.body 里放控件 ...
    """

    def __init__(self, parent):
        """创建滚动容器。

        参数：
            parent: 父容器。
        返回：
            无返回值。
        """
        super().__init__(parent)
        theme.paint(self, bg="card")
        # 画布按 20 像素一个单位滚动，滚轮和滚动条都用这个步长。
        self._canvas = tk.Canvas(self, highlightthickness=0, bd=0,
                                 yscrollincrement=WHEEL_STEP)
        theme.paint(self._canvas, bg="card")
        self.body = tk.Frame(self._canvas)
        theme.paint(self.body, bg="card")
        self._window = self._canvas.create_window((0, 0), window=self.body, anchor="nw")
        self._bar = SlimScrollbar(self, command=self._on_scroll, width=8)
        # 滚动条先摆好再放画布，画布才能只占剩下的宽度（和日志视图一致）。
        self._bar.pack(side=tk.RIGHT, fill=tk.Y)
        self._canvas.pack(side=tk.LEFT, fill=tk.BOTH, expand=True)
        self.body.bind("<Configure>", self._on_body_configure)
        self._canvas.bind("<Configure>", self._on_canvas_configure)
        # 滚轮挂到顶层窗口，鼠标停在本容器上时才滚动，免得抢别的区域的事件。
        self._wheel_id = self.winfo_toplevel().bind("<MouseWheel>", self._on_wheel,
                                                   add="+")

    def on_theme(self):
        """主题切换后刷新容器、画布与内容区底色。

        返回：
            无返回值。
        """
        theme.paint(self, bg="card")
        theme.paint(self._canvas, bg="card")
        theme.paint(self.body, bg="card")

    def destroy(self):
        """销毁前解绑顶层窗口上的滚轮事件，避免留下孤儿回调。

        返回：
            无返回值。
        """
        if self._wheel_id is not None:
            try:
                self.winfo_toplevel().unbind("<MouseWheel>", self._wheel_id)
            except tk.TclError:
                pass
            self._wheel_id = None
        super().destroy()

    # ------------------------------------------------------------------ 内部实现
    def _on_body_configure(self, _event):
        """内容区尺寸变化：更新滚动范围并同步滚动条。

        参数：
            _event: Configure 事件，未使用。
        返回：
            无返回值。这里直接用内容区的请求高度算滚动范围，不用 canvas.bbox("all")：
            内容区第一次 Configure 时 bbox 还没算出来，会返回 None，滚动范围就永远是空的，
            表现是内容超出高度后依然滚不动、底部设置项看不到。
        """
        self._canvas.configure(
            scrollregion=(0, 0, self._canvas.winfo_width(),
                          max(self.body.winfo_reqheight(), self._canvas.winfo_height())))
        self._sync_scroll()

    def _on_canvas_configure(self, event):
        """画布尺寸变化：把内容区宽度拉满，同时按新高度重算滚动范围。

        参数：
            event: Configure 事件，取新的宽度。
        返回：
            无返回值。窗口变高时内容可能变得放得下，滚动范围要跟着更新。
        """
        self._canvas.itemconfigure(self._window, width=event.width)
        self._canvas.configure(
            scrollregion=(0, 0, event.width,
                          max(self.body.winfo_reqheight(), event.height)))
        self._sync_scroll()

    def _sync_scroll(self):
        """把画布当前的滚动位置同步给滚动条。

        返回：
            无返回值。内容全部放得下时滑块会占满整条轨道。
        """
        self._bar.set(*self._canvas.yview())

    def _on_scroll(self, action, *args):
        """滚动条拖动回调。

        参数：
            action: 滚动动作名，目前只会是 "moveto"。
            *args: 动作参数，moveto 带一个 0 到 1 的比例。
        返回：
            无返回值。
        """
        if action != "moveto" or not args:
            return
        self._canvas.yview_moveto(args[0])

    def _on_wheel(self, event):
        """滚轮事件：鼠标停在本容器里时滚动内容。

        参数：
            event: 滚轮事件，delta 为正表示向上滚。
        返回：
            "break" 表示事件到此为止，不再传给别的控件。
        """
        if not self._pointer_inside(event):
            return None
        steps = -int(event.delta / 120.0 * 3)
        if steps == 0:
            steps = -1 if event.delta > 0 else 1
        self._canvas.yview_scroll(steps, "units")
        self._sync_scroll()
        return "break"

    def _pointer_inside(self, event):
        """判断鼠标当前位置是否落在本容器范围内。

        参数：
            event: 滚轮事件，提供屏幕坐标。
        返回：
            True 表示鼠标在本容器或其子控件上。
        """
        widget = self.winfo_containing(event.x_root, event.y_root)
        while widget is not None:
            if widget is self:
                return True
            widget = widget.master
        return False
