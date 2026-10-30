# -*- coding: utf-8 -*-
"""可鼠标拖动的两栏分隔条。"""

import tkinter as tk

import theme

HANDLE_SIZE = 6    # 分隔条自身的厚度（像素）
MIN_SIZE = 48      # 任意一栏允许的最小尺寸（像素）


class Splitter(tk.Frame):
    """把区域分成两栏，中间是可拖动的分隔条。

    用法：
        split = Splitter(parent, orient="vertical", ratio=0.7)
        ... 内容放进 split.first 与 split.second ...

    orient="horizontal" 表示左右分栏（first 在左），"vertical" 表示上下分栏（first 在上）。
    第一栏尺寸由分隔条控制，第二栏自动占满剩余空间；容器尺寸变化时，只要用户还没
    手动拖过，就按 ratio 重算第一栏尺寸。
    """

    def __init__(self, parent, orient="horizontal", ratio=0.5,
                 min_first=MIN_SIZE, min_second=MIN_SIZE, live=True):
        """创建分隔条。

        参数：
            parent: 父容器。
            orient: "horizontal" 左右分栏，"vertical" 上下分栏。
            ratio: 第一栏占可用空间的比例（不含分隔条本身）。
            min_first: 第一栏最小尺寸（像素）。
            min_second: 第二栏最小尺寸（像素）。
            live: True 拖动时实时改宽；False 拖动时只画一条引导线、松手才重排。
                  @note 实时模式每移动一个像素就要重排并重绘整窗。本机实测整窗重绘
                        约 0.8~0.9 秒（连 144 个普通 Frame 的窗口也一样，跟控件结构无关），
                        实时拖会完全拖不动；改成引导线后拖动只画一条 2px 线。
        返回：
            无返回值。
        """
        super().__init__(parent)
        theme.paint(self, bg="bg")
        self._orient = orient
        self._ratio = float(ratio)
        self._min_first = min_first
        self._min_second = min_second
        self._live = bool(live)
        self._user_moved = False    # 用户拖过之后就不再跟随容器尺寸重算比例
        self._size = 0              # 第一栏当前尺寸（像素）
        self._drag_from = None      # 拖动起点（屏幕坐标）
        self._drag_size = 0         # 拖动开始那一刻第一栏的尺寸
        self._pending = 0           # 非实时拖动时松手要应用的尺寸
        self._guide = None          # 非实时拖动时的引导线控件
        self._second_visible = True  # 第二栏是否展开（收起时第一栏独占整块区域）

        side = tk.LEFT if orient == "horizontal" else tk.TOP
        fill = tk.Y if orient == "horizontal" else tk.X
        self.first = tk.Frame(self)
        self.first.pack(side=side, fill=fill)
        self.first.pack_propagate(False)
        theme.paint(self.first, bg="bg")
        self.handle = tk.Frame(self, width=HANDLE_SIZE, height=HANDLE_SIZE,
                               cursor="sb_h_double_arrow" if orient == "horizontal"
                               else "sb_v_double_arrow")
        theme.paint(self.handle, bg="border")
        self.handle.pack(side=side, fill=fill)
        self.second = tk.Frame(self)
        self.second.pack(side=side, fill=tk.BOTH, expand=True)
        theme.paint(self.second, bg="bg")
        self.handle.bind("<Enter>", self._on_handle_enter)
        self.handle.bind("<Leave>", self._on_handle_leave)
        self.handle.bind("<Button-1>", self._on_drag_start)
        self.handle.bind("<B1-Motion>", self._on_drag)
        self.handle.bind("<ButtonRelease-1>", self._on_drag_end)
        self.bind("<Configure>", self._on_configure)

    # ------------------------------------------------------------------ 对外接口
    def set_ratio(self, ratio, force=False):
        """设置第一栏比例。

        参数：
            ratio: 新的比例，取值 0 到 1。
            force: True 时即使用户手动拖过也强制套用新比例。
        返回：
            无返回值。
        """
        self._ratio = float(ratio)
        if force:
            self._user_moved = False
        if not self._user_moved:
            self._apply(round((self._total_pixels() - HANDLE_SIZE) * self._ratio))

    @property
    def orient(self):
        """当前分栏方向。"""
        return self._orient

    def set_second_visible(self, visible):
        """展开或收起第二栏。

        参数：
            visible: True 显示两栏，False 让第一栏独占整块区域（分隔条一起收起）。
        返回：
            无返回值。姿态幂等，重复调用同一种状态不会反复重排。
        @note 收起第二栏后第一栏不再是定宽，必须改成 fill + expand 才能跟着父容器长大；
              重新展开时再把它还原成定宽，交给分隔条按比例分配。
        """
        visible = bool(visible)
        if visible == self._second_visible:
            return
        self._second_visible = visible
        side = tk.LEFT if self._orient == "horizontal" else tk.TOP
        fill = tk.Y if self._orient == "horizontal" else tk.X
        if visible:
            # 展开：第一栏回到定宽、分隔条与第二栏按原顺序 pack 回来。
            self.first.pack_configure(fill=fill, expand=False)
            self.handle.pack(side=side, fill=fill)
            self.second.pack(side=side, fill=tk.BOTH, expand=True)
            self._user_moved = False
            self._apply(round((self._total_pixels() - HANDLE_SIZE) * self._ratio))
        else:
            # 收起：先摘掉分隔条与第二栏，再把第一栏改成铺满，否则会留一条空轨道。
            self.handle.pack_forget()
            self.second.pack_forget()
            self.first.pack_configure(fill=tk.BOTH, expand=True)
            self._size = 0

    def second_visible(self):
        """第二栏当前是否展开。"""
        return self._second_visible

    # ------------------------------------------------------------------ 内部实现
    def _total_pixels(self):
        """分隔条容器在分栏方向上的像素尺寸。"""
        if self._orient == "horizontal":
            return self.winfo_width()
        return self.winfo_height()

    def _apply(self, size):
        """把第一栏尺寸限制到合法范围后应用。

        参数：
            size: 期望的第一栏尺寸（像素）。
        返回：
            无返回值。合法上限随容器尺寸动态计算，保证第二栏不小于 min_second。
        """
        # 第二栏收起时第一栏是铺满的，没有「第一栏尺寸」可言，改动它反而会把布局顶歪。
        if not self._second_visible:
            return
        size = self._clamp(size)
        if size == self._size:
            return
        self._size = size
        if self._orient == "horizontal":
            self.first.configure(width=size)
        else:
            self.first.configure(height=size)

    def _clamp(self, size):
        """把第一栏尺寸收敛到合法范围。

        参数：
            size: 期望的第一栏尺寸（像素）。
        返回：
            夹在 [min_first, 总长 - 手柄 - min_second] 之间的整数尺寸。
        """
        total = self._total_pixels()
        upper = max(self._min_first, total - HANDLE_SIZE - self._min_second)
        return max(self._min_first, min(int(size), upper))

    def _on_configure(self, event):
        """容器尺寸变化时重算分栏。

        参数：
            event: Configure 事件。
        返回：
            无返回值。用户拖过之后保持用户设定的尺寸，只做合法性收敛。
        """
        if event.widget is not self:
            return
        # 收起状态下不按比例重算：第一栏此刻由 pack 铺满，重算会把它按定宽压回去。
        if not self._second_visible:
            return
        total = self._total_pixels()
        if total <= HANDLE_SIZE + self._min_first + self._min_second:
            return
        if self._user_moved:
            self._apply(self._size)
        else:
            self._apply(round((total - HANDLE_SIZE) * self._ratio))

    def _on_handle_enter(self, _event):
        """鼠标移入分隔条时高亮。"""
        theme.paint(self.handle, bg="accent")

    def _on_handle_leave(self, _event):
        """鼠标移出分隔条时恢复常规颜色。"""
        if self._drag_from is None:
            theme.paint(self.handle, bg="border")

    def _on_drag_start(self, event):
        """开始拖动，记录起点。"""
        self._drag_from = event.x_root if self._orient == "horizontal" else event.y_root
        self._drag_size = self._size
        theme.paint(self.handle, bg="accent")
        # 业务条件：非实时模式下先把引导线摆到当前分栏位置，拖动期间只移动这条线。
        if not self._live:
            self._pending = self._size
            self._show_guide()

    def _on_drag(self, event):
        """拖动中按位移调整第一栏尺寸。"""
        if self._drag_from is None:
            return
        now = event.x_root if self._orient == "horizontal" else event.y_root
        size = self._clamp(self._drag_size + (now - self._drag_from))
        self._user_moved = True
        # 业务条件：实时模式直接改宽，更跟手；非实时模式只移动引导线，
        # 松手才真正重排（整窗重排在这类环境上要几百毫秒，逐帧重排等于拖不动）。
        if self._live:
            self._apply(size)
        elif size != self._pending:
            self._pending = size
            self._move_guide()

    def _on_drag_end(self, _event):
        """结束拖动。"""
        dragging = self._drag_from is not None
        self._drag_from = None
        theme.paint(self.handle, bg="border")
        # 业务条件：非实时拖动松手时才把引导线位置落成真实分栏尺寸。
        if not self._live and dragging:
            self._hide_guide()
            self._apply(self._pending)

    def _show_guide(self):
        """显示拖动引导线。

        返回：
            无返回值。引导线是本容器里一条 2px 的细条，拖动时只移动它，
            不触发整窗重排。
        """
        if self._guide is None:
            self._guide = tk.Frame(self)
            theme.paint(self._guide, bg="accent")
        self._place_guide()
        self._guide.lift()

    def _move_guide(self):
        """把引导线移到当前待应用的尺寸位置。"""
        if self._guide is not None:
            self._place_guide()

    def _hide_guide(self):
        """隐藏拖动引导线。"""
        if self._guide is not None:
            self._guide.place_forget()

    def _place_guide(self):
        """按 _pending 把引导线摆到分栏边界上。

        返回：
            无返回值。横向分栏画竖线，纵向分栏画横线。
        """
        if self._guide is None:
            return
        if self._orient == "horizontal":
            self._guide.place(x=self._pending + HANDLE_SIZE // 2, y=0, width=2,
                              relheight=1)
        else:
            self._guide.place(x=0, y=self._pending + HANDLE_SIZE // 2, height=2,
                              relwidth=1)
