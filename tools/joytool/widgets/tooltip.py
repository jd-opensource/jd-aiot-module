# -*- coding: utf-8 -*-
"""鼠标悬浮提示：给显示不下完整内容的控件补一个浮层。"""

import tkinter as tk

import theme

OFFSET_Y = 4      # 提示窗与控件底边的间距（像素）


def attach(widget, text):
    """给控件挂一个悬浮提示。

    参数：
        widget: 要挂提示的控件。
        text: 提示文字；空串表示到时改用控件当前显示的文字。
    返回：
        无返回值。提示窗用 Toplevel 现建现销，不显示时不占窗口资源。
    """
    state = {"window": None}

    def _show(_event):
        """鼠标进入：在控件下方弹出提示窗。

        参数：
            _event: 进入事件，未使用。
        返回：
            无返回值。
        """
        content = text if text else widget.cget("text")
        if not content or state["window"] is not None:
            return
        window = tk.Toplevel(widget)
        window.wm_overrideredirect(True)
        window.attributes("-topmost", True)
        label = tk.Label(window, text=content, font=theme.ui(theme.FS_XS),
                         justify=tk.LEFT, bd=0)
        theme.paint(label, bg="elevated", fg="text")
        label.pack(padx=theme.SP_SM, pady=theme.SP_XS)
        window.update_idletasks()
        x = widget.winfo_rootx()
        y = widget.winfo_rooty() + widget.winfo_height() + OFFSET_Y
        window.wm_geometry(f"+{x}+{y}")
        state["window"] = window

    def _hide(_event):
        """鼠标离开：销毁提示窗。

        参数：
            _event: 离开事件，未使用。
        返回：
            无返回值。
        """
        if state["window"] is not None:
            state["window"].destroy()
            state["window"] = None

    widget.bind("<Enter>", _show, add="+")
    widget.bind("<Leave>", _hide, add="+")
