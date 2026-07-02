#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
ESP32 串口日志 GUI 监视器 (类串口助手)

- 自动识别 ESP32 原生 USB-Serial 口 (VID 0x303A), 可手选/刷新
- 固件全量打印, 本工具:
    * 全量落盘到 logs/serial-<时间>.log (每行带 PC 接收时间, 5M 滚动上限)
    * 终端只显示勾选等级的行 (V/D/I/W/E/RAW), 实时增删, 不改固件不复现
- 断线自动重连 (仿 VSCode): 断开/等待重连/已重连/等待日志 都有提示, 掉电重上电不卡顿
- 同时解析两套日志格式:
    joyinside : [I][07-02 15:05:36.125]: msg
    ESP_LOG   : I (33463) wifi: msg
    其余无标记的裸 printf -> RAW 桶

纯标准库 + pyserial, 无需额外安装 (Python 3.8+)。
"""

import os
import re
import time
import queue
import threading
import datetime
import logging
import logging.handlers

import tkinter as tk
from tkinter import ttk, scrolledtext

import serial
import serial.tools.list_ports


# ---------------------------------------------------------------------------
# 常量
# ---------------------------------------------------------------------------
ESP32_VID = 0x303A            # Espressif 官方 VID, 精确锁定原生 USB-Serial/JTAG 口
DEFAULT_BAUD = 115200
LOG_MAX_BYTES = 5 * 1024 * 1024   # 单文件 5M 上限
LOG_BACKUP = 1                    # 额外保留 1 个备份 (设 0 则硬上限 5M)
MEM_MAX_LINES = 50000             # 内存缓冲上限 (磁盘为全量, 内存仅供重渲染)
MAX_VIEW_LINES = 6000             # 文本框最多保留行数 (超出删旧行, 保证长时间滚动不卡)
MAX_PER_TICK = 800                # 每次刷新最多消费的行数 (防爆刷卡顿, 余量下一帧继续)
IDLE_SEC = 30.0                   # 已连接但静默超过该秒数 -> 提示"等待日志输出"
RECONNECT_SEC = 1.0               # 断线后重连尝试间隔

# 等级: 显示字母 -> 颜色 (高亮色, 深底护眼)
LEVELS = ["V", "D", "I", "W", "E", "RAW"]
LEVEL_LABEL = {   # 复选框显示全称 (内部仍用单字母做解析)
    "V": "VERBOSE", "D": "DEBUG", "I": "INFO",
    "W": "WARN", "E": "ERROR", "RAW": "RAW",
}
LEVEL_COLOR = {
    "V":   "#b5bcc2",   # 柔灰(提亮)
    "D":   "#9cc9ff",   # 亮蓝
    "I":   "#8ae68a",   # 亮绿
    "W":   "#ffc06e",   # 亮琥珀
    "E":   "#ff8585",   # 亮红
    "RAW": "#ededed",   # 近白中性 (无标记裸打印)
}
MON_COLOR = "#ffe066"   # 工具自身提示 (连接/断开/等待) - 亮金黄
BG_COLOR = "#1e1e1e"
FG_COLOR = "#f5f5f5"    # 默认前景, 整体提亮

# 深色模式配色 (工具栏/按钮/下拉/输入框/状态栏)
PANEL_BG = "#2b2b2b"    # 工具栏底
BTN_BG = "#3c3c3c"      # 按钮底
BTN_ACTIVE = "#4a4a4a"  # 按钮悬停/按下
ENTRY_BG = "#333333"    # 输入框/下拉框底
SEL_BG = "#4a5a7a"      # 选中高亮

_ANSI_RE = re.compile(r"\x1b\[[0-9;]*m")
# joyinside: [I][...]  |  ESP_LOG: I (12345) tag:
_JOY_RE = re.compile(r"^\[([VDIWE])\]\[")
_ESP_RE = re.compile(r"^([VDIWE]) \(\d+\)")


def detect_esp32_port():
    """返回第一个 VID=0x303A 的串口设备名, 找不到返回 None。"""
    for p in serial.tools.list_ports.comports():
        if p.vid == ESP32_VID:
            return p.device
    return None


def list_ports():
    return [p.device for p in serial.tools.list_ports.comports()]


def parse_level(line):
    """从一行日志解析等级字母, 无法识别归 RAW。"""
    m = _JOY_RE.match(line)
    if m:
        return m.group(1)
    m = _ESP_RE.match(line)
    if m:
        return m.group(1)
    return "RAW"


class SerialMonitor(tk.Tk):
    def __init__(self):
        super().__init__()
        self.title("ESP32 串口日志监视器")
        self._center_window(1100, 720)

        self.ser = None
        self.reader_thread = None
        self.stop_flag = threading.Event()
        self.q = queue.Queue()

        self.port = None
        self.baud = DEFAULT_BAUD
        self.active = False        # 用户是否处于"已启动监视"状态 (含重连等待)
        self.connected = False     # 串口当前是否真正打开
        self.last_activity = time.monotonic()
        self.idle_notified = False

        self.records = []          # [(ts_str, level, text)] 内存(受 MEM_MAX_LINES 限)
        self.pending = []          # 本帧待插入 [(level, text)], drain 末尾一次性刷新
        self.paused = False
        self.rx_count = 0
        self.log_path = None
        self.file_logger = None

        self.level_vars = {lv: tk.BooleanVar(value=(lv != "V")) for lv in LEVELS}
        self.autoscroll_var = tk.BooleanVar(value=True)
        self.reset_on_connect_var = tk.BooleanVar(value=False)  # 默认连接不复位
        self.search_var = tk.StringVar(value="")

        self._build_ui()
        self._refresh_ports(select_esp32=True)
        self.after(50, self._drain_queue)
        self.protocol("WM_DELETE_WINDOW", self._on_close)

    # ---------------------------------------------------------------- UI
    def _center_window(self, w, h):
        """窗口在屏幕居中显示。"""
        sw = self.winfo_screenwidth()
        sh = self.winfo_screenheight()
        x = max(0, (sw - w) // 2)
        y = max(0, (sh - h) // 2)
        self.geometry(f"{w}x{h}+{x}+{y}")

    def _build_ui(self):
        self.configure(bg=PANEL_BG)
        self._init_dark_style()

        def mkbtn(parent, text, cmd, width=6):
            return tk.Button(parent, text=text, command=cmd, width=width,
                             bg=BTN_BG, fg=FG_COLOR, activebackground=BTN_ACTIVE,
                             activeforeground=FG_COLOR, relief=tk.FLAT, bd=0,
                             highlightthickness=0, cursor="hand2")

        def mklabel(parent, text):
            return tk.Label(parent, text=text, bg=PANEL_BG, fg=FG_COLOR)

        top = tk.Frame(self, bg=PANEL_BG, padx=6, pady=6)
        top.pack(fill=tk.X)

        mklabel(top, "端口:").pack(side=tk.LEFT)
        self.port_cb = ttk.Combobox(top, width=12, state="readonly", style="Dark.TCombobox")
        self.port_cb.pack(side=tk.LEFT, padx=(2, 4))
        mkbtn(top, "刷新", lambda: self._refresh_ports(select_esp32=True), width=5).pack(side=tk.LEFT)

        mklabel(top, "波特率:").pack(side=tk.LEFT, padx=(10, 0))
        self.baud_cb = ttk.Combobox(top, width=9, style="Dark.TCombobox", values=[
            "115200", "74880", "230400", "460800", "921600"])
        self.baud_cb.set(str(DEFAULT_BAUD))
        self.baud_cb.pack(side=tk.LEFT, padx=(2, 8))

        self.connect_btn = mkbtn(top, "连接", self._toggle_connect)
        self.connect_btn.pack(side=tk.LEFT)

        tk.Checkbutton(top, text="连接时复位", variable=self.reset_on_connect_var,
                       fg=FG_COLOR, bg=PANEL_BG, activebackground=PANEL_BG,
                       activeforeground=FG_COLOR, selectcolor=BTN_BG,
                       highlightthickness=0, bd=0).pack(side=tk.LEFT, padx=(10, 0))

        # 等级过滤复选框
        lv_frame = tk.Frame(self, bg=PANEL_BG, padx=6, pady=2)
        lv_frame.pack(fill=tk.X)
        mklabel(lv_frame, "显示等级:").pack(side=tk.LEFT)
        for lv in LEVELS:
            cb = tk.Checkbutton(lv_frame, text=LEVEL_LABEL[lv], variable=self.level_vars[lv],
                                command=self._rerender,
                                fg=LEVEL_COLOR[lv], bg=PANEL_BG,
                                activebackground=PANEL_BG, activeforeground=LEVEL_COLOR[lv],
                                selectcolor=BTN_BG, highlightthickness=0, bd=0, padx=5)
            cb.pack(side=tk.LEFT, padx=1)

        mklabel(lv_frame, "  搜索:").pack(side=tk.LEFT, padx=(10, 0))
        se = tk.Entry(lv_frame, textvariable=self.search_var, width=24,
                      bg=ENTRY_BG, fg=FG_COLOR, insertbackground=FG_COLOR,
                      relief=tk.FLAT, highlightthickness=1, highlightbackground="#555",
                      highlightcolor=SEL_BG)
        se.pack(side=tk.LEFT, padx=2, ipady=1)
        se.bind("<KeyRelease>", lambda e: self._rerender())

        tk.Checkbutton(lv_frame, text="自动滚动", variable=self.autoscroll_var,
                       fg=FG_COLOR, bg=PANEL_BG, activebackground=PANEL_BG,
                       activeforeground=FG_COLOR, selectcolor=BTN_BG,
                       highlightthickness=0, bd=0).pack(side=tk.LEFT, padx=(10, 0))
        self.pause_btn = mkbtn(lv_frame, "暂停", self._toggle_pause)
        self.pause_btn.pack(side=tk.LEFT, padx=2)
        mkbtn(lv_frame, "清屏", self._clear_view).pack(side=tk.LEFT)

        # 文本区
        self.text = scrolledtext.ScrolledText(self, wrap=tk.NONE, font=("Consolas", 11),
                                              bg=BG_COLOR, fg=FG_COLOR, insertbackground=FG_COLOR,
                                              relief=tk.FLAT, bd=0)
        self.text.pack(fill=tk.BOTH, expand=True, padx=6, pady=4)
        for lv in LEVELS:
            self.text.tag_config(lv, foreground=LEVEL_COLOR[lv])
        self.text.tag_config("MON", foreground=MON_COLOR)
        self.text.configure(state=tk.DISABLED)

        # 状态栏
        self.status = tk.StringVar(value="未连接")
        tk.Label(self, textvariable=self.status, bg="#252525", fg="#bdbdbd",
                 anchor=tk.W, padx=8, pady=3).pack(fill=tk.X, side=tk.BOTTOM)

    def _init_dark_style(self):
        """深色 ttk 样式 (仅下拉框还是 ttk 控件)。"""
        style = ttk.Style()
        try:
            style.theme_use("clam")
        except tk.TclError:
            pass
        style.configure("Dark.TCombobox", fieldbackground=ENTRY_BG, background=BTN_BG,
                        foreground=FG_COLOR, arrowcolor=FG_COLOR, bordercolor="#555",
                        lightcolor=BTN_BG, darkcolor=BTN_BG, selectbackground=SEL_BG,
                        selectforeground=FG_COLOR)
        style.map("Dark.TCombobox",
                  fieldbackground=[("readonly", ENTRY_BG), ("disabled", ENTRY_BG)],
                  foreground=[("readonly", FG_COLOR)],
                  selectbackground=[("readonly", ENTRY_BG)],
                  selectforeground=[("readonly", FG_COLOR)])
        # 下拉弹出列表 (Listbox) 也改深色
        self.option_add("*TCombobox*Listbox.background", ENTRY_BG)
        self.option_add("*TCombobox*Listbox.foreground", FG_COLOR)
        self.option_add("*TCombobox*Listbox.selectBackground", SEL_BG)
        self.option_add("*TCombobox*Listbox.selectForeground", FG_COLOR)

    def _refresh_ports(self, select_esp32=False):
        ports = list_ports()
        self.port_cb["values"] = ports
        if select_esp32:
            esp = detect_esp32_port()
            if esp and esp in ports:
                self.port_cb.set(esp)
                return
        if ports and not self.port_cb.get():
            self.port_cb.set(ports[0])

    # ---------------------------------------------------------------- 连接
    def _toggle_connect(self):
        if self.active:
            self._stop()
        else:
            self._start()

    def _start(self):
        port = self.port_cb.get().strip()
        if not port:
            self.status.set("!! 未选择端口")
            return
        try:
            self.baud = int(self.baud_cb.get())
        except ValueError:
            self.baud = DEFAULT_BAUD
        self.port = port

        self._open_logfile()
        self.active = True
        self.stop_flag.clear()
        self.reader_thread = threading.Thread(target=self._reader, daemon=True)
        self.reader_thread.start()
        self.connect_btn.config(text="断开")

    def _stop(self):
        self.active = False
        self.stop_flag.set()
        if self.reader_thread:
            self.reader_thread.join(timeout=1.5)
            self.reader_thread = None
        if self.ser:
            try:
                self.ser.close()
            except Exception:
                pass
            self.ser = None
        self.connected = False
        self.connect_btn.config(text="连接")
        self._emit_monitor("=== 已停止监视 ===")
        self._update_status()

    def _open_logfile(self):
        logs_dir = os.path.join(os.path.dirname(os.path.abspath(__file__)), "logs")
        os.makedirs(logs_dir, exist_ok=True)
        ts = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
        self.log_path = os.path.join(logs_dir, f"serial-{ts}.log")
        lg = logging.getLogger(f"serial-{ts}")
        lg.setLevel(logging.INFO)
        lg.handlers.clear()
        h = logging.handlers.RotatingFileHandler(
            self.log_path, maxBytes=LOG_MAX_BYTES, backupCount=LOG_BACKUP, encoding="utf-8")
        h.setFormatter(logging.Formatter("%(message)s"))
        lg.addHandler(h)
        lg.propagate = False
        self.file_logger = lg

    def _open_serial(self):
        """打开串口。默认不触发芯片复位。
        ESP32(尤其 S3 原生 USB-Serial/JTAG) 的 RTS 接 EN(复位)、DTR 接 IO0(boot);
        pyserial 默认开口会拉高 DTR/RTS -> 芯片复位, 关口释放又复位一次。
        默认把两根线置 False, 做到"连接/断开都不复位"; 勾选"连接时复位"则主动发一次
        复位脉冲(IO0 保持高 -> 正常启动, 可看开机 log)。"""
        ser = serial.Serial()
        ser.port = self.port
        ser.baudrate = self.baud
        ser.timeout = 0.2
        ser.dtr = False
        ser.rts = False
        ser.open()
        if self.reset_on_connect_var.get():
            self._reset_chip(ser)
        return ser

    def _reset_chip(self, ser):
        """连接时复位到运行模式(可看开机 log)。
        原生 USB-Serial/JTAG(VID 303A) 与普通 USB-UART 桥的复位时序不同, 按 VID 选择:
        原生口用 esptool 的 USBJTAGSerialReset 序列, 普通桥用经典自动复位。"""
        vid = None
        for p in serial.tools.list_ports.comports():
            if p.device == self.port:
                vid = p.vid
                break
        if vid == ESP32_VID:
            # 原生 USB-Serial/JTAG: 复位到"运行模式"。
            # 关键: IO0(DTR) 全程保持高(dtr=False), 只脉冲 EN(RTS), 否则会进下载模式。
            ser.rts = False
            ser.dtr = False   # idle, IO0 高
            time.sleep(0.1)
            ser.rts = True    # 请求复位: EN 低; DTR 保持 False => IO0 高 => 正常启动
            ser.dtr = False
            ser.rts = True    # Windows 仅在设 RTS 时才传播 DTR, 再设一次确保生效
            time.sleep(0.1)
            ser.rts = False   # 释放 EN => 启动到运行模式
            ser.dtr = False
        else:
            # 经典 USB-UART 桥自动复位: IO0 保持高 -> 正常启动
            ser.dtr = False
            ser.rts = True    # EN = LOW  (复位)
            time.sleep(0.1)
            ser.dtr = False
            ser.rts = False   # EN = HIGH (释放, 重启)
            time.sleep(0.05)

    def _sleep_responsive(self, sec):
        """可被 stop_flag 打断的等待。"""
        end = time.monotonic() + sec
        while time.monotonic() < end:
            if self.stop_flag.is_set():
                return
            time.sleep(0.1)

    # ---------------------------------------------------------------- 读串口 / 重连线程
    def _reader(self):
        buf = b""
        waiting_notified = False
        while not self.stop_flag.is_set():
            # 1) 确保端口已打开, 否则不断重试 (掉电/拔插后自动恢复)
            if self.ser is None:
                try:
                    self.ser = self._open_serial()
                    buf = b""
                    waiting_notified = False
                    self.q.put(("EVT", "connected"))
                except Exception:
                    if not waiting_notified:
                        self.q.put(("EVT", "waiting_port"))
                        waiting_notified = True
                    self._sleep_responsive(RECONNECT_SEC)
                    continue
            # 2) 读数据
            try:
                data = self.ser.read(4096)
            except Exception:
                # 掉线: 关口, 置空, 下轮重连
                try:
                    self.ser.close()
                except Exception:
                    pass
                self.ser = None
                self.q.put(("EVT", "disconnected"))
                continue
            if not data:
                continue
            # 3) 拆行 -> 落盘 + 入队
            buf += data
            while b"\n" in buf:
                raw, buf = buf.split(b"\n", 1)
                line = raw.decode("utf-8", errors="replace").rstrip("\r")
                line = _ANSI_RE.sub("", line)
                ts = datetime.datetime.now().strftime("%H:%M:%S.%f")[:-3]
                if self.file_logger:
                    self.file_logger.info(f"[{ts}] {line}")
                self.q.put(("LINE", ts, line))

    # ---------------------------------------------------------------- 主线程消费
    def _drain_queue(self):
        n = 0
        try:
            while n < MAX_PER_TICK:      # 节流: 一次最多处理 MAX_PER_TICK 行, 防爆刷卡顿
                item = self.q.get_nowait()
                kind = item[0]
                if kind == "LINE":
                    _, ts, line = item
                    self._on_line(ts, line)
                elif kind == "EVT":
                    self._on_event(item[1])
                n += 1
        except queue.Empty:
            pass

        self._flush_pending()      # 一帧内一次性插入, 滚动更流畅

        # 已连接但长时间无输出 -> 提示等待
        if self.connected and not self.idle_notified:
            if time.monotonic() - self.last_activity > IDLE_SEC:
                self._emit_monitor("… 等待日志打印 (设备已连接, 暂无输出)")
                self.idle_notified = True

        self._update_status()
        self.after(50, self._drain_queue)

    def _on_line(self, ts, line):
        level = parse_level(line)
        self.records.append((ts, level, line))
        if len(self.records) > MEM_MAX_LINES:
            del self.records[:len(self.records) - MEM_MAX_LINES]
        self.rx_count += 1
        self.last_activity = time.monotonic()
        self.idle_notified = False
        if not self.paused and self._pass_filter(level, line):
            self.pending.append((level, line))

    def _on_event(self, evt):
        if evt == "connected":
            self.connected = True
            self.last_activity = time.monotonic()
            self.idle_notified = False
            self._emit_monitor(f"=== 已连接 {self.port} @ {self.baud} ===")
        elif evt == "disconnected":
            self.connected = False
            self._emit_monitor("=== 工具已断开连接 (设备掉线/拔出), 正在等待重连… ===")
        elif evt == "waiting_port":
            self.connected = False
            self._emit_monitor(f"… 等待设备 {self.port} 上线 (插入/上电即自动连接)")

    def _emit_monitor(self, msg):
        """工具自身提示: 落盘 + 始终显示 (不受等级/搜索过滤)。"""
        ts = datetime.datetime.now().strftime("%H:%M:%S.%f")[:-3]
        if self.file_logger:
            self.file_logger.info(f"[{ts}] >>> {msg}")
        self.records.append((ts, "MON", msg))
        if not self.paused:
            self.pending.append(("MON", msg))

    def _pass_filter(self, level, line):
        if level == "MON":
            return True
        if not self.level_vars.get(level, self.level_vars["RAW"]).get():
            return False
        s = self.search_var.get().strip()
        if s and s.lower() not in line.lower():
            return False
        return True

    def _flush_pending(self):
        if not self.pending:
            return
        self.text.configure(state=tk.NORMAL)
        for level, line in self.pending:
            self.text.insert(tk.END, line + "\n", level)
        self.pending.clear()
        # 限制文本框行数, 删掉最旧的, 避免长时间运行越滚越卡
        total = int(self.text.index("end-1c").split(".")[0])
        if total > MAX_VIEW_LINES:
            self.text.delete("1.0", f"{total - MAX_VIEW_LINES + 1}.0")
        self.text.configure(state=tk.DISABLED)
        if self.autoscroll_var.get():
            self.text.see(tk.END)

    def _rerender(self):
        self.pending.clear()
        self.text.configure(state=tk.NORMAL)
        self.text.delete("1.0", tk.END)
        shown = [(lv, ln) for ts, lv, ln in self.records if self._pass_filter(lv, ln)]
        shown = shown[-MAX_VIEW_LINES:]
        for level, line in shown:
            self.text.insert(tk.END, line + "\n", level)
        self.text.configure(state=tk.DISABLED)
        if self.autoscroll_var.get():
            self.text.see(tk.END)

    # ---------------------------------------------------------------- 按钮
    def _toggle_pause(self):
        self.paused = not self.paused
        self.pause_btn.config(text="继续" if self.paused else "暂停")
        if not self.paused:
            self._rerender()

    def _clear_view(self):
        self.records.clear()
        self.pending.clear()
        self.text.configure(state=tk.NORMAL)
        self.text.delete("1.0", tk.END)
        self.text.configure(state=tk.DISABLED)

    def _update_status(self):
        parts = []
        if not self.active:
            parts.append("未连接")
        elif self.connected:
            parts.append(f"已连接 {self.port}@{self.baud}")
        else:
            parts.append(f"等待 {self.port} 重连…")
        parts.append(f"收到 {self.rx_count} 行")
        if self.log_path:
            size = os.path.getsize(self.log_path) if os.path.exists(self.log_path) else 0
            parts.append(f"日志: {os.path.basename(self.log_path)} ({size/1024:.0f}KB)")
        if self.paused:
            parts.append("[已暂停显示]")
        self.status.set("   |   ".join(parts))

    def _on_close(self):
        self._stop()
        self.destroy()


if __name__ == "__main__":
    SerialMonitor().mainloop()
