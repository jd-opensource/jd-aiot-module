#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
JOYTOOL 串口助手页 —— 串口监视 / 升级 / 产测 / 音频 / MCU 升级测试。

作为 SerialPage(tk.Frame) 嵌入主窗口侧边栏, 与 JOYINSIDE 页融合为一个工具。
日志显示用 VirtualLogView (Canvas 虚拟列表), 百万行不卡。
"""

import os
import re
import sys
import time
import json
import math
import queue
import struct
import shutil
import hashlib
import threading
import datetime
import logging
import logging.handlers
import subprocess

import tkinter as tk
from tkinter import ttk, filedialog, messagebox

import serial
import serial.tools.list_ports

import theme
from logview import VirtualLogView
from audio_record_controller import AudioRecordController


# ---------------------------------------------------------------------------
# 常量
# ---------------------------------------------------------------------------
ESP32_VID = 0x303A            # Espressif 官方 VID, 精确锁定原生 USB-Serial/JTAG 口
DEFAULT_BAUD = 115200
LOG_MAX_BYTES = 20 * 1024 * 1024  # 单文件 20M 上限
LOG_BACKUP = 10                   # 额外保留 10 个备份 → 共 ~220M, 够挂机 ~2 天全程留存 (按 ~1KB/s 估)
MAX_PER_TICK = 2000               # 每次刷新最多消费的行数 (防爆刷卡顿, 余量下一帧继续)
XMODEM_LOG_MAX_LINES = 1500       # XModem 接收日志框最多保留行数 (大固件长传会刷上千行, 必须裁剪)
# ESP32 端断点续传重连窗口最长 60s (STREAM_GET_TIMEOUT_MS), 本端无数据容忍必须更长,
# 否则 ESP32 还在等重连, PC 端先报"传输中断"放弃 -> 大固件升级必断。120s 留足余量。
XMODEM_IDLE_TIMEOUT_S = 120
# 日志刷新帧率: 活跃时 ~50Hz(每帧只追加少量行, see(END) 步进更小, 滚动更丝滑; flush+重绘<2ms 撑得住);
# 无数据时降到 ~10Hz, 挂机省 CPU(下一批日志最多迟 ~100ms 开始刷, 基本无感)。
REFRESH_MS = 20
IDLE_REFRESH_MS = 100
# 渲染节拍: 脏帧的 idle 绘制(视口在底部时全量折行布局)实测 ~100-150ms, 与批量大小无关 ——
# 每帧都插 = 每帧都付 = 帧率塌到 5-8fps (日志一多就卡)。故跟随模式按 [行数 | 时间] 双阈值
# 攒批: 攒够 FLUSH_MIN_LINES 行且距上次 ≥FLUSH_MIN_S 才刷, 或距上次 ≥FLUSH_MAX_S 强制刷。
# 低速率(≤300行/s)时 ~1.7Hz 刷新, CPU ~20%; 高速率下限频 ~6.7Hz。
# 上滚阅读中降到 ~1Hz: 期间布局保持干净, 滚动事件只花 ~2-7ms; 否则每个滚动事件
# 付一次全量布局 = "滑动困难"的根源。
FLUSH_MIN_LINES = 400
FLUSH_MIN_S = 0.15
FLUSH_MAX_S = 0.6
FLUSH_READ_INTERVAL_S = 1.0
# 状态栏刷新限频: rx 计数每帧都变, 每帧 set 标签会触发整窗重绘 (~100ms/次, 见
# _update_status 注释), 是可见窗口帧率塌陷的元凶之一; 2Hz 刷新感知无差。
STATUS_INTERVAL_S = 0.5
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
MON_COLOR = "#f6e27a"   # 工具自身提示 (连接/断开/等待) - 亮金黄
BG_COLOR = "#242424"    # 主日志区底: 终端暗灰
FG_COLOR = "#d7e8ee"    # 默认前景: 冷白偏青
MUTED_FG = "#9ab2bd"    # 次要文字 (提示/占位)

# TUI 风格配色 (暗灰底 + 青色标题条 + 蓝青边框)
PANEL_BG = "#2b2b2b"    # 工具栏/卡片底
CARD_BG = "#252a2b"     # 卡片内底 (产测/MCU 页分区)
BTN_BG = "#35383a"      # 按钮底: 与面板拉开
BTN_ACTIVE = "#42575c"  # 按钮悬停/按下
BTN_FG = "#d7e8ee"      # 按钮字
ENTRY_BG = "#1f2223"    # 输入框/下拉框底
ENTRY_BORDER = "#6fa8dc"  # 输入框/卡片边框
ENTRY_BORDER_FOCUS = "#63d7d9"  # 输入框聚焦边框 (主题青)
SEL_BG = "#2d6f8f"      # 选中高亮: 深蓝青

# 主界面切换标签栏配色 (调试 / 产测 / 音频 / MCU升级测试 / 升级)
HEADER_BG = "#63d7d9"     # 顶部 TUI 标题条
HEADER_FG = "#1f2526"
TAB_BAR_BG = "#202020"    # 标签栏底
TAB_BG = "#2b2b2b"        # 非激活标签底
TAB_ACTIVE_BG = "#63d7d9"  # 激活标签底
TAB_FG = "#9ab2bd"        # 非激活标签字
TAB_ACTIVE_FG = "#1f2526" # 激活标签字
TAB_ACCENT = "#8fd7ff"    # 激活标签底部高亮条
STATUS_BG = "#6fa8dc"     # 底部状态条
STATUS_FG = "#1f2526"

# 搜索高亮背景 (虚拟列表当前匹配行底色)
SEARCH_BG = "#3a3a1f"
SEARCH_DEBOUNCE_MS = 200    # 搜索输入防抖 (键入停顿后才应用, 避免逐键重渲染卡顿)

# 主操作按钮醒目配色 (青色主操作)
SEND_BG = "#63d7d9"      # 发送/启动: 主题青
SEND_ACTIVE = "#7ee7e9"
LOOP_BG = "#caa24a"      # 循环发送: 琥珀, 与主操作区分
LOOP_ACTIVE = "#ddb85c"

# 编译/烧录按钮 & 命令
TOOL_BG = "#6fa8dc"      # 编译/烧录按钮: 蓝青
TOOL_ACTIVE = "#8fd7ff"

# ── 间距系统: 8pt 网格 (garden-skills craft-quality 纪律: 同类元素间距必须同档) ──
SP_1 = 5    # 紧凑: 控件内文字与边、相邻小控件
SP_2 = 10   # 常规: 控件间默认间距
SP_3 = 14   # 区块: 同区组内分块
SP_4 = 18   # 分区: 不同功能区之间
SP_5 = 24   # 大留白: 页面级分区

# ── 字体层级 (≤2 family: 等宽 Consolas 用于日志/数据, 系统无衬线用于标签/按钮) ──
# 档位: 10(次要标注) / 11(正文) / 13(强调值) / 20(占位大标题) / 28(数值显示)
FONT_UI = ""                       # 系统默认无衬线 (标签/按钮/复选框)
FONT_MONO = "Consolas"             # 等宽 (日志/状态栏/端口名)
F_LABEL = (FONT_UI, 10, "bold")     # 次要标注 (端口:/波特率:)
F_BODY = (FONT_UI, 11)              # 正文标签
F_BODY_B = (FONT_UI, 11, "bold")    # 强调标签
F_VALUE = (FONT_UI, 13, "bold")     # 数值 (增益值)
F_BIG = (FONT_UI, 20, "bold")       # 占位页大标题
F_HUGE = (FONT_UI, 28, "bold")      # 音量大数值
F_LOG = (FONT_MONO, 11)             # 日志正文
F_LOG_B = (FONT_MONO, 11, "bold")   # 日志标题/状态栏
F_TAB = (FONT_MONO, 11, "bold")     # 顶部标签
F_TOOL = (FONT_UI, 10, "bold")     # 工具栏小按钮
F_TREE_H = (FONT_UI, 10, "bold")   # 表头

# ── 主题配色: 从 theme.py 映射到本文件遗留的全局颜色常量 (UI 代码按常量取色) ──
DEFAULT_THEME = "dark"


def _load_palette():
    """把 theme.py 当前主题色映射到本文件的全局颜色常量。启动与切换主题时调用。"""
    g = globals()
    c = theme.colors()
    lv = theme.level_colors()
    g["LEVEL_COLOR"] = lv
    g["MON_COLOR"] = theme.mon_color()
    g["BG_COLOR"] = c["bg"]
    g["FG_COLOR"] = c["text"]
    g["MUTED_FG"] = c["muted"]
    g["PANEL_BG"] = c["card"]
    g["CARD_BG"] = c["card"]
    g["BTN_BG"] = c["elevated"]
    g["BTN_ACTIVE"] = c["border"]
    g["BTN_FG"] = c["text"]
    g["ENTRY_BG"] = c["elevated"]
    g["ENTRY_BORDER"] = c["border"]
    g["ENTRY_BORDER_FOCUS"] = c["accent"]
    g["SEL_BG"] = c["select"]
    g["HEADER_BG"] = c["panel"]
    g["HEADER_FG"] = c["text"]
    g["TAB_BAR_BG"] = c["panel"]
    g["TAB_BG"] = c["panel"]
    g["TAB_ACTIVE_BG"] = c["nav_active_bg"]
    g["TAB_FG"] = c["muted"]
    g["TAB_ACTIVE_FG"] = c["text"]
    g["TAB_ACCENT"] = c["accent"]
    g["STATUS_BG"] = c["status_bg"]
    g["STATUS_FG"] = c["muted"]
    g["SEARCH_BG"] = c["accent_soft"]
    g["SEND_BG"] = c["accent"]
    g["SEND_ACTIVE"] = c["accent_hover"]
    g["LOOP_BG"] = c["warn"]
    g["LOOP_ACTIVE"] = c["warn"]
    g["TOOL_BG"] = c["elevated"]
    g["TOOL_ACTIVE"] = c["border"]
def _default_project_root():
    """从源码或 exe 位置向上查找 ESP-IDF 工程根。"""
    base = os.path.dirname(sys.executable) if getattr(sys, "frozen", False) else os.path.dirname(os.path.abspath(__file__))
    path = os.path.abspath(base)
    while True:
        if os.path.isfile(os.path.join(path, "CMakeLists.txt")) and os.path.isdir(os.path.join(path, "main")):
            return path
        parent = os.path.dirname(path)
        if parent == path:
            return os.path.abspath(os.path.join(base, "..", ".."))
        path = parent


PROJECT_ROOT = _default_project_root()
# ESP-IDF PowerShell profile: dot-source 后一次性设好 IDF_PATH/venv/ninja 并提供 idf.py
IDF_PROFILE = r"C:\Espressif\tools\Microsoft.v5.5.4.PowerShell_profile.ps1"
TOOL_LABEL = {"build": "编译", "flash": "烧录", "buildflash": "编译+烧录"}

# US673 串口透传升级: PC 经 ESP32 原生USB 直连 US673 跑 CIAS OTA(参考 docs/cias_ota_tool_gui.py)。
# ESP32 收到进入命令即桥接(静音日志 + 原生USB<->UART2 裸转发), 之后本工具直接说 CIAS 协议烧 US673。
PT_ENTER_AID = 0x0F0B         # AT/spec 进入透传命令(无payload); 对齐 ESP32 PROTOCOL_CMD_US673_PASSTHROUGH
# ---- CIAS 协议(桥接后直连 US673) ----
CIAS_MAGIC = 0x5A5AA5A5
CIAS_VERSION = 0x0001
CIAS_DEF_FILL = 0x12345678
CIAS_HDR_SZ = 16
CIAS_OTA_START = 0x0501
CIAS_OTA_DATA = 0x0502
CIAS_OTA_SUCESS = 0x0503
CIAS_OTA_FAIL = 0x050F
CIAS_OTA_CHECKSUM_ERR = 0x0513
CIAS_OTA_DATA_OK = 0x0514
CIAS_OTA_DATA_FINISH = 0x0515
PT_PKT_SIZE = 1020            # OTA_DATA 载荷 = seq(4B)+data, 须 ≤ CIAS_MAX_DATA_LEN(1024) → data ≤ 1020
PT_RESP_TIMEOUT = 5.0         # 单帧响应超时
PT_FINISH_TIMEOUT = 120.0     # DATA_FINISH 后等 US673 校验/换bank
PT_MAX_RETRY = 100            # 单帧最大重试
PT_MAX_SIZE = 2 * 1024 * 1024
# "退出桥接"魔术字(8B): OTA 收尾后下发, ESP32 转发路径扫到即重启退出桥接, 两端退出同步(对齐
# ESP32 cias_uart_codec.c BRIDGE_EXIT_MAGIC)。防 US673 升级后自重启的裸字节泄露成乱码。
PT_EXIT_MAGIC = bytes([0x5E, 0x71, 0x3D, 0xB0, 0x0B, 0xE1, 0x17, 0x99])

# ---- 产测 (Factory test) AT 命令 (aid); 回包 aid = 请求 aid | 0x8000 ----
FT_RSP_BIT       = 0x8000
FT_FACTORY_RESET = 0x0203   # 恢复出厂设置 (会触发重启, 无回包) — 独立按钮手动触发
FT_ENTER         = 0x0F01   # 进入产测          -> rsp 1B status(0=OK)
FT_WRITE_WIFI    = 0x0F02   # 下发 WiFi         -> rsp 1B status(0=OK, 仅表示参数合法+已发起连接)
FT_READ_VERSION  = 0x0F03   # 查固件版本        -> rsp payload = ASCII 版本串
FT_READ_WIFI     = 0x0F04   # 查 WiFi 连接状态  -> rsp 1B: 0=已连,1=断开,2=连接中,3=失败
FT_AUDIO         = 0x0F06   # 音频测试          -> rsp 1B status; payload[0]: 0=停,1=播1K,2=静音,3=回环
# WiFi 状态字 (at_factory.c factory_wifi_status_t)
FT_WIFI_CONNECTED = 0
FT_WIFI_FAILED    = 3
# 音频测试 mode (仅用回环: 同时驱动 MIC+SPK; 1K 纯播放已不再走产测流程)
FT_AUDIO_STOP = 0x00
FT_AUDIO_LOOP = 0x03
# 固件限值 (at_factory.c: FACTORY_SSID_MAX / FACTORY_PASSWORD_MAX)
FT_SSID_MAX = 31
FT_PWD_MAX  = 63
# 产测支持的最低固件版本 (低于此版本缺 USB-JTAG 回传镜像等改动, 产测无法跑通)
FT_MIN_VERSION     = (2, 1, 1)
FT_MIN_VERSION_STR = "V2.1.1"
# 时序
FT_RESP_TIMEOUT  = 3.0      # 单条命令回包超时 (s)
FT_WIFI_POLL_SEC = 1.0      # WiFi 状态轮询间隔 (s)
FT_WIFI_TIMEOUT  = 30.0     # WiFi 连接总超时 (s)
FT_MANUAL_TIMEOUT = 120.0   # 人工判定超时 (s)


_ANSI_RE = re.compile(r"\x1b\[[0-9;]*m")
# joyinside(旧): [I][...]  |  joyinside(新): I [07-28 01:54:26.338] tag:  |  ESP_LOG: I (12345) tag:
_JOY_RE = re.compile(r"^\[([VDIWE])\]\[")
_JOY2_RE = re.compile(r"^([VDIWE]) \[")
_ESP_RE = re.compile(r"^([VDIWE]) \(\d+\)")


def _now_hms():
    """当前时间 HH:MM:SS (本地)。高频日志路径用: 比 datetime.now().strftime 少一次
    datetime 对象构造与一次 strftime 解析, 热路径上每行省一点。"""
    t = time.time()
    return time.strftime("%H:%M:%S", time.localtime(t))


def _now_hms_ms():
    """当前时间 HH:MM:SS.mmm (本地, 毫秒)。高频日志路径用: 取代
    datetime.now().strftime('%H:%M:%S.%f')[:-3] —— 后者要算 6 位微秒再切片, 这里只取
    整数毫秒拼尾, 省掉微秒格式化与切片两步。"""
    t = time.time()
    return time.strftime("%H:%M:%S", time.localtime(t)) + ".%03d" % int((t * 1000) % 1000)


# XMODEM-CRC16 查表 (多项式 0x1021, 初值 0)。预计算 256 项, 运行时每字节 1 次查表+异或,
# 取代逐位 8 次循环 —— 大固件 (几万包×128B) 接收时 CRC 是热点, 查表快约 8 倍。
_CRC16_XMODEM_TABLE = []
for _b in range(256):
    _c = _b << 8
    for _ in range(8):
        _c = ((_c << 1) ^ 0x1021) & 0xFFFF if _c & 0x8000 else (_c << 1) & 0xFFFF
    _CRC16_XMODEM_TABLE.append(_c)
_CRC16_XMODEM_TABLE = tuple(_CRC16_XMODEM_TABLE)


def app_dir():
    """程序所在目录: 源码运行=脚本目录; PyInstaller 打包后=exe 所在目录。
    这样打包成 exe 后, logs/ 与 commands.json 都保存到 exe 旁边(可编辑、退出后仍保留),
    而不是 onefile 的临时解包目录(退出即丢)。"""
    if getattr(sys, "frozen", False):
        return os.path.dirname(sys.executable)
    return os.path.dirname(os.path.abspath(__file__))


def resource_path(name):
    """打包进 exe 的只读资源(如 app.ico)路径: onefile 运行时解到 sys._MEIPASS,
    源码模式则取脚本目录。与 app_dir() 不同——资源不在 exe 旁边。"""
    base = getattr(sys, "_MEIPASS", os.path.dirname(os.path.abspath(__file__)))
    return os.path.join(base, name)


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
    m = _JOY2_RE.match(line)
    if m:
        return m.group(1)
    m = _ESP_RE.match(line)
    if m:
        return m.group(1)
    return "RAW"


# AT 回包解读: payload 的类型由 commands.json 里每条命令的 fmt 字段给出(数据驱动,
# 以后加命令只改 json 不改本文件)。回包命令字 = 请求命令字 | 0x8000(固件约定)。
def _req_aid_of(data_str, is_hex):
    """从一条 TX 命令的 data 取请求命令字(AT 帧字节 [4:6]); 非 AT 帧返回 None。"""
    if not is_hex:
        return None
    try:
        b = bytes.fromhex(re.sub(r"[\s,]+", "", data_str))
    except ValueError:
        return None
    if len(b) < 8 or b[0] != 0x41 or b[1] != 0x54 or b[2] != 0x00 or b[3] != 0x01:
        return None
    return (b[4] << 8) | b[5]


def fmt_at_payload(payload, kind):
    """按指定类型把 AT 回包负载转换为可读文本。

    参数：
        payload：AT 回包的原始负载字节。
        kind：负载解码类型，支持 str、u8、u16、u32、status、audio_test 和 raw。
    返回：
        解码后的可读字符串；未知类型按自动规则转换。
    """
    n = len(payload)
    if kind == "str":
        return '"' + payload.decode("ascii", "replace") + '"'
    if kind == "u8" and n >= 1:
        return str(payload[0])
    if kind == "u16" and n >= 2:
        return str(int.from_bytes(payload[:2], "big"))
    if kind == "u32" and n >= 4:
        return str(int.from_bytes(payload[:4], "big"))
    if kind == "status" and n >= 1:
        return {0x00: "OK", 0xFF: "FAIL", 0x01: "BAD_ARG"}.get(payload[0], f"0x{payload[0]:02X}")
    # 类型为录音测试且负载长度符合固定8字节布局时解析服务状态。
    if kind == "audio_test" and n == 8:
        # result表示设备返回的录音服务处理结果。
        result = {
            0: "OK",
            1: "BAD_ARG",
            2: "BUSY",
            3: "NO_NETWORK",
            4: "START_FAIL",
            5: "CLEANUP_FAIL",
        }.get(payload[0], f"0x{payload[0]:02X}")
        # ip表示设备返回的点分十进制IPv4地址。
        ip = ".".join(map(str, payload[2:6]))
        # port表示设备返回的大端WebSocket端口。
        port = int.from_bytes(payload[6:8], "big")
        return f"result={result}, enabled={payload[1]}, ws={ip}:{port}"
    if kind == "raw":
        return payload.hex(" ").upper()
    # auto 兜底: 全可打印 -> 文本; 1/2/4 字节 -> 十六进制+十进制; 其它 -> hex
    if n and all(32 <= b < 127 for b in payload):
        return '"' + payload.decode("ascii") + '"'
    if n in (1, 2, 4):
        return f"0x{payload.hex().upper()} ({int.from_bytes(payload, 'big')})"
    return payload.hex(" ").upper()


class SerialPage(tk.Frame):
    def __init__(self, app, parent=None, **kw):
        """初始化串口助手页面及其全部任务状态。

        参数：
            self：当前串口页面实例。
            app：主应用对象，用于页面联动和窗口控制。
            parent：承载串口页面的父级Tk容器。
            kw：传递给tk.Frame的其他关键字参数。
        返回：
            无返回值。
        """
        super().__init__(parent, **kw)
        self.app = app
        _load_palette()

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

        self.paused = False
        self._paused_buffer = []   # 暂停期间攒下的行 (level, line), 恢复时一次性补入视图
        self.rx_count = 0
        self.log_path = None
        self.file_logger = None
        self.file_handler = None   # 当前日志文件 handler, 断开/重连时须 close 释放句柄

        # ── 编译/烧录任务状态 ──
        self._tool_running = False    # 是否有编译/烧录子进程在跑 (互斥)
        self._tool_reconnect = False  # 烧录前主动断开的, 烧完自动重连

        # ── US673 串口透传升级状态 ──
        self._lota_running = False            # 升级进行中 (与编译/烧录/发送互斥)
        self._lota_cancel = threading.Event() # worker 轮询该标志中止
        self._lota_file = None                # 已选固件路径
        self._passthru_active = False         # 桥接激活: reader 改为裸 CIAS 帧解析(而非文本行)
        self._passthru_buf = bytearray()      # reader 线程的 CIAS 帧重组缓冲
        self._ota_resp_queue = queue.Queue()  # reader 解析出的 OTA 响应帧 (cmd,data) 投递给 worker

        # ── 产测状态 ──
        self._factory_running = False              # 产测进行中 (与编译/烧录/发送/OTA 互斥)
        self._factory_cancel = threading.Event()   # worker 轮询该标志中止
        self._factory_resp_queue = queue.Queue()   # reader 投递的 AT 回包 (aid, payload)
        self._factory_manual_evt = threading.Event()  # 人工判定完成信号
        self._factory_manual_result = None            # 人工判定结果 (True/False)
        self.ft_ssid_var = tk.StringVar(value="")
        self.ft_pwd_var = tk.StringVar(value="")
        self._load_factory_cfg()

        # ── 音频页状态 ──
        # reader 解析出音量/gain 回包后投递到此队列, 主线程 _drain_queue 消费 -> 更新右侧状态区。
        # 与 _factory_resp_queue 同模式: 回包统一入口 _emit_at_frame 里按 aid 分发。
        self._audio_state_queue = queue.Queue()
        # 录音UI队列接收控制器投递的结构化界面事件。
        self._record_ui_queue = queue.Queue()
        # 录音控制器负责串口命令、WebSocket、HTTP及WAV生命周期。
        self._record_controller = AudioRecordController(
            app_dir(),
            self._record_serial_send,
            self._record_ui_queue,
        )
        self._record_busy = False       # 后台录音动作运行时禁止冲突的手动AT和循环发送
        self._play_wav_path = ""       # UI显示的用户源WAV路径，不是可能生成的临时16k文件

        # ── MCU XModem 升级测试状态 ──
        # 独立于调试页 self.ser 的第二路串口: ESP32 的 UART1 经 USB 转串口单独接到 PC,
        # 与 USB-JTAG 调试口物理不同, 故这里完全独立打开/读取, 不复用主 reader。
        self._xser = None                     # 独立串口对象
        self._xmodem_running = False          # 接收进行中
        self._xmodem_cancel = threading.Event()  # worker 轮询该标志中止
        self._xmodem_gen = 0                  # worker 代际: 启动递增, 退出时只在自己是最新的 gen 才投递 DONE
        self._xmodem_file = None               # 已保存的固件路径 (完成/失败后用于提示)
        self._xmodem_bytes = 0                 # 已接收字节数
        self._xmodem_pkts = 0                  # 已接收成功包数
        self._xmodem_bad = 0                   # CRC/帧错包数
        self._xmodem_last_id = 0              # 上一个成功包序号 (检测跳号/重复)
        self._xmodem_fw_size = 0              # 固件总字节数 (AT 握手解出, 0=未知)
        self._xmodem_total_pkts = 0           # 固件总包数 (由 fw_size 算出, 0=未知)
        self._xmodem_block = 0                # 数据块大小 (首包 SOH=128 / STX=1024 时确定, 0=未知)
        self._xstat_last = ""                 # 上次状态栏文本 (主线程轮询刷新时去重)
        self._xf_can = threading.Event()       # 发送双 CAN 并退出
        self._xf_drop_ack = threading.Event()  # 持续丢弃数据 ACK
        self._xf_pid_reboot = threading.Event() # 模拟 MCU 重启后发送 PID 帧
        self._xf_eot_nack = threading.Event()  # 下一次 EOT 回复 NACK
        self._xf_eot_no_ack = threading.Event() # 持续丢弃 EOT ACK
        self._xf_nack_once = threading.Event() # 下一包回复 NACK
        self._xf_buttons = []

        # ── 渲染节流状态 (缩放/最小化更顺滑) ──
        self._visible = True          # 窗口是否可见 (最小化时置 False, 暂停渲染)
        self._last_resize = 0.0       # 最近一次窗口缩放/拖动时刻 (其后 200ms 内暂缓插入)
        self._at_bottom = True        # 视口是否在底部: 上滚置 False 暂停自动跟随, 免每帧强制布局
        self._last_flush_t = 0.0      # 上次真正插入文本的时刻 (渲染节拍限频用)
        self._last_status_t = 0.0     # 上次状态栏刷新时刻 (状态栏限频用)
        # 状态栏分段去重: 各段文本没变就不 set, 免去 20Hz 无谓重绘
        self._last_conn = None        # 上次连接态文本
        self._last_rx = None           # 上次收到行数文本
        self._last_log = None          # 上次日志文件文本
        self._last_pause = None        # 上次暂停标记文本
        self._status_size = 0         # 缓存的日志文件大小
        self._status_size_t = 0.0     # 上次查文件大小的时刻

        self.level_vars = {lv: tk.BooleanVar(value=(lv != "V")) for lv in LEVELS}
        self.autoscroll_var = tk.BooleanVar(value=True)
        self.reset_on_connect_var = tk.BooleanVar(value=False)  # 默认连接不复位
        self.search_var = tk.StringVar(value="")
        self.project_root_var = tk.StringVar(value="")  # 留空使用默认工程目录
        self.only_match_var = tk.BooleanVar(value=False)  # 搜索是否只显示匹配行(旧行为)

        # ── 搜索状态 ──
        self._search_after = None     # 搜索防抖 after 句柄

        # ── 发送面板状态 ──
        self.commands = []            # [{label,hex,data,delay_ms,loop}] 命令表数据 = Treeview 数据源
        self.at_rsp_spec = {}         # aid(响应字) -> (名称, fmt类型); 由 commands.json 的 fmt 构建
        self.loop_flag = threading.Event()   # 循环发送运行中
        self._loop_thread = None             # 产测接管串口前等待旧循环线程退出
        self.hex_send_var = tk.BooleanVar(value=True)      # 自由发送: HEX
        self.crlf_var = tk.BooleanVar(value=False)         # 自由发送: 文本追加\r\n
        self.free_send_var = tk.StringVar(value="")
        # 命令表编辑区: 选中 Treeview 某行 -> 载入这组变量编辑 -> 改动写回 self.commands + 刷新该行。
        # 表格用单个 Treeview(而非几百个逐行控件), 切窗恢复时整窗重绘从 ~550ms 降到 ~60ms(实测)。
        self.edit_loop_var = tk.BooleanVar(value=False)
        self.edit_hex_var = tk.BooleanVar(value=True)
        self.edit_data_var = tk.StringVar(value="")
        self.edit_label_var = tk.StringVar(value="")
        self.edit_delay_var = tk.StringVar(value="1000")
        self._editing_iid = None      # 当前编辑区对应的行 iid(= commands 索引字符串)
        self._load_commands()

        self._build_ui()
        self._refresh_ports(select_esp32=True)
        self.after(REFRESH_MS, self._drain_queue)
        self.bind("<Configure>", self._on_configure)

    # ---------------------------------------------------------------- UI
    def _build_ui(self):
        self.configure(bg=theme.get("bg"))
        self._init_dark_style()

        # 顶部子标签切换栏 (监视 / 产测 / 音频 / MCU升级 / 升级)
        self._build_view_switcher()

        # 内容容器: 五页共处一区, 切换时 pack/forget (隐藏页不参与重绘, 省 CPU)
        self.views = tk.Frame(self, bg=BG_COLOR)
        self.views.pack(fill=tk.BOTH, expand=True)
        self.page_debug = tk.Frame(self.views, bg=PANEL_BG)
        self.page_factory = tk.Frame(self.views, bg=BG_COLOR)
        self.page_audio = tk.Frame(self.views, bg=BG_COLOR)
        self.page_mcu = tk.Frame(self.views, bg=BG_COLOR)
        self.page_upgrade = tk.Frame(self.views, bg=BG_COLOR)
        self._pages = {"debug": self.page_debug, "factory": self.page_factory,
                       "audio": self.page_audio, "mcu": self.page_mcu,
                       "upgrade": self.page_upgrade}
        self._build_debug_page(self.page_debug)
        self._build_factory_page(self.page_factory)
        self._build_mcu_page(self.page_mcu)
        self._build_audio_page(self.page_audio)
        self._build_upgrade_page(self.page_upgrade)
        self._show_view("debug")

    def _build_view_switcher(self):
        """串口助手页子标签栏: 监视 / 产测 / 音频 / MCU升级 / 升级。"""
        self._tab_bar = tk.Frame(self, bg=TAB_BAR_BG)
        self._tab_bar.pack(fill=tk.X, side=tk.TOP)
        self._tab_cells = []
        self._view_btns = {}
        self._view_accents = {}
        for key, label in (("debug", "监视"), ("factory", "产测"), ("audio", "音频"),
                           ("mcu", "MCU 升级"), ("upgrade", "升级")):
            cell = tk.Frame(self._tab_bar, bg=TAB_BAR_BG)
            cell.pack(side=tk.LEFT, padx=(0, 2))
            self._tab_cells.append(cell)
            b = tk.Button(cell, text=label, command=lambda k=key: self._show_view(k),
                          bg=TAB_BG, fg=TAB_FG, activebackground=TAB_ACTIVE_BG,
                          activeforeground=TAB_ACTIVE_FG, relief=tk.FLAT, bd=0,
                          highlightthickness=0, cursor="hand2",
                          font=F_TAB, padx=SP_3, pady=6)
            b.pack(fill=tk.X)
            accent = tk.Frame(cell, bg=TAB_BAR_BG, height=2)
            accent.pack(fill=tk.X)
            self._hover_button(b, TAB_BG, TAB_ACTIVE_BG)
            self._view_btns[key] = b
            self._view_accents[key] = accent

        self._loop_global_btn = tk.Button(
            self._tab_bar, text="停止循环", command=self._toggle_loop,
            bg=LOOP_BG, fg="#1a1a1a", activebackground=LOOP_ACTIVE,
            activeforeground="#1a1a1a", relief=tk.FLAT, bd=0,
            highlightthickness=0, cursor="hand2", font=F_TAB, padx=SP_3, pady=5)
        self._hover_button(self._loop_global_btn, LOOP_BG, LOOP_ACTIVE)

        # 标签栏底部一条细分隔线, 与内容区拉开层次
        self._tab_sep = tk.Frame(self, bg=ENTRY_BORDER, height=1)
        self._tab_sep.pack(fill=tk.X, side=tk.TOP)

    def _show_view(self, key):
        """切换主界面: 显示目标页, 其余 pack_forget (隐藏页不重绘)。"""
        if key not in self._pages:
            return
        self._current_view = key
        for k, p in self._pages.items():
            if k == key:
                p.pack(fill=tk.BOTH, expand=True)
            else:
                p.pack_forget()
        for k, b in self._view_btns.items():
            active = (k == key)
            base = TAB_ACTIVE_BG if active else TAB_BG
            b.config(bg=base,
                     fg=TAB_ACTIVE_FG if active else TAB_FG,
                     activebackground=TAB_ACTIVE_BG,
                     activeforeground=TAB_ACTIVE_FG,
                     font=F_TAB)
            b._hover_base = base
            b._hover_active = TAB_ACTIVE_BG
        # 激活标签底部高亮条显主题青, 非激活透明融入背景
        for k, acc in self._view_accents.items():
            acc.config(bg=TAB_ACCENT if k == key else TAB_BAR_BG)

    def _build_placeholder(self, parent, title, subtitle):
        """产测/音频页占位: 居中标题 + 副标题 (功能待实现, 先放几个字)。"""
        box = tk.Frame(parent, bg=BG_COLOR)
        box.place(relx=0.5, rely=0.5, anchor="center")
        tk.Label(box, text=title, bg=BG_COLOR, fg=FG_COLOR,
                 font=F_BIG).pack(pady=(0, SP_2))
        tk.Label(box, text=subtitle, bg=BG_COLOR, fg=MUTED_FG,
                 font=F_BODY).pack()

    # ---- 音频页 (控制 + 状态) ----
    # AT 帧格式: 41 54 00 01 <cmd> <plen> <payload...> <cksum>, cksum = sum(bytes) & 0xFF
    # 回包 aid = 请求 cmd | 0x8000 (固件约定)
    VOL_SET_CMD   = 0x0402   # 设置音量: payload[0]=vol(0..100)        -> rsp 0x8402 status
    VOL_GET_CMD   = 0x0401   # 获取音量                              -> rsp 0x8401 u8
    VOICE_PARAM_SET_CMD = 0x0204  # MIC/AEC 浮点增益 + RMS 默认参数 + 音量曲线
    KWS_SENS_CMD  = 0x041E   # 设置唤醒词/命令词灵敏度偏移: payload=[唤醒词偏移, 命令词偏移](各s8, 单位0.1) -> rsp 0x841E status
    # 回包 aid
    VOL_RSP         = 0x8401
    VOICE_PARAM_RSP = 0x8204
    KWS_SENS_RSP    = 0x841E

    # 灵敏度偏移范围与精度: 正负 10.0, 步进 0.1; 下发时按 0.1 为单位转成单字节
    KWS_SENS_LIMIT = 10.0
    KWS_SENS_SCALE = 10
    # US673 唤醒词与离线命令词编译期默认阈值, 协议下发的是分别叠加在这两个默认值上的偏移
    KWS_SENS_WAKEUP_THRED = -4.0
    KWS_SENS_CMD_THRED = -4.0

    RMS_TYPE_DEFAULT = 1
    RMS_P1_DEFAULT = 120900
    RMS_P2_DEFAULT = -168956
    RMS_P3_DEFAULT = 0

    # 音量曲线类型: 0=模组默认音量表(并清除已保存曲线), 1=对数曲线, 2=自定义曲线
    VOL_CURVE_TYPE_DEFAULT = 0
    VOL_CURVE_TYPE_LOG = 1
    VOL_CURVE_TYPE_CUSTOM = 2
    # 曲线类型下拉框显示名, 顺序与上面的类型编号一致
    VOL_CURVE_LABELS = ("默认曲线", "对数曲线", "自定义曲线")
    # 曲线 dB 上限: 模组最大增益 14602 对应 -1.00dB, 超过的档位会被模组截断
    VOL_CURVE_DB_LIMIT = -100
    # 自定义曲线默认采样点, 对应音量 1、10...100, 单位 dB×100
    VOL_CURVE_POINTS_DEFAULT = (-3000, -1694, -1301, -1061, -908,
                                -781, -678, -590, -514, -448, -388)
    # 自定义曲线采样点对应的音量档位
    VOL_CURVE_POINT_VOLS = (1, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100)
    # 对数曲线默认参数: 最大 dB×100、最小 dB×100、系数 K×100
    VOL_CURVE_LOG_DEFAULT = (-100, -3000, 300)

    def _at_frame(self, cmd, payload=b""):
        """组装 AT 帧: 魔数+版本+cmd+plen+payload+校验和。返回 hex 串供 _tx。"""
        b = bytes([0x41, 0x54, 0x00, 0x01,
                   (cmd >> 8) & 0xFF, cmd & 0xFF,
                   (len(payload) >> 8) & 0xFF, len(payload) & 0xFF]) + payload
        return (b + bytes([sum(b) & 0xFF])).hex(" ").upper()

    def _build_audio_page(self, parent):
        """音频页: 左控制(音量/MIC增益/AEC增益) + 右状态(设备回包实时显示)。
        左侧用 LabelFrame 分区, 后续加控件只需加新 Frame, 音量不独占。"""

        # 左右两栏: 左控制(可扩展) 右状态(固定宽)
        left_outer = tk.Frame(parent, bg=BG_COLOR)
        left_outer.pack(side=tk.LEFT, fill=tk.BOTH, expand=True, padx=(SP_2, SP_1), pady=SP_2)
        right = tk.Frame(parent, bg=BG_COLOR)
        right.pack(side=tk.RIGHT, fill=tk.Y, padx=(SP_1, SP_2), pady=SP_2)

        # 左栏控件较多, 窗口高度不够时会超出可用高度, 用画布加垂直滚动条承载, 避免底部控件被裁掉。
        self._audio_canvas = tk.Canvas(left_outer, bg=BG_COLOR, highlightthickness=0, bd=0)
        # audio_vsb是左栏控制区的垂直滚动条, 只在内容超出画布高度时显示。
        self._audio_vsb = ttk.Scrollbar(left_outer, orient=tk.VERTICAL,
                                        command=self._audio_canvas.yview,
                                        style="Log.Vertical.TScrollbar")
        self._audio_canvas.configure(yscrollcommand=self._audio_vsb.set)
        self._audio_canvas.pack(side=tk.LEFT, fill=tk.BOTH, expand=True)
        left = tk.Frame(self._audio_canvas, bg=BG_COLOR)
        # audio_window是画布内承载全部控制控件的窗口, 宽度始终跟随画布可用宽度。
        self._audio_window = self._audio_canvas.create_window((0, 0), window=left, anchor="nw")
        left.bind("<Configure>", lambda _e: self._audio_refresh_scroll())
        self._audio_canvas.bind("<Configure>", lambda e: self._audio_canvas_resize(e.width))

        self._build_audio_ctrl(left)
        # 左栏各控件都响应滚轮, 指针停在控件上也能滚动左栏。
        self._bind_audio_wheel(left)
        self._build_audio_state(right)

    def _audio_canvas_resize(self, width):
        """画布宽度变化时让左栏跟随画布宽度, 并刷新滚动条显示。

        参数：
            self：当前串口页面实例，用于调整左栏窗口宽度。
            width：画布当前可用宽度，单位像素。
        返回：
            无返回值。
        """
        self._audio_canvas.itemconfigure(self._audio_window, width=width)
        self._audio_refresh_scroll()

    def _audio_refresh_scroll(self):
        """刷新左栏滚动范围, 并在内容高度超出画布时显示垂直滚动条。

        参数：
            self：当前串口页面实例，用于更新滚动区域与滚动条显示状态。
        返回：
            无返回值。
        """
        # region是左栏全部控件的包围盒, 其高度决定是否需要滚动。
        region = self._audio_canvas.bbox("all")
        if region is None:
            return
        self._audio_canvas.configure(scrollregion=region)
        # need_scroll为真表示左栏内容比画布高, 需要显示垂直滚动条。
        need_scroll = (region[3] - region[1]) > self._audio_canvas.winfo_height()
        # 只在需要的状态与当前显示状态不一致时调整, 避免反复布局抖动。
        if need_scroll and not self._audio_vsb.winfo_ismapped():
            self._audio_vsb.pack(side=tk.RIGHT, fill=tk.Y)
            # 重新 pack 画布使其排在滚动条之后, 保证滚动条先占用右侧宽度。
            self._audio_canvas.pack(side=tk.LEFT, fill=tk.BOTH, expand=True)
        # 内容能完整放下时收起滚动条, 并把左栏回到顶部。
        elif not need_scroll and self._audio_vsb.winfo_ismapped():
            self._audio_vsb.pack_forget()
            self._audio_canvas.yview_moveto(0)

    def _bind_audio_wheel(self, widget):
        """给左栏控件递归绑定鼠标滚轮, 使指针停在控件上也能滚动左栏。

        参数：
            self：当前串口页面实例，用于驱动左栏画布滚动。
            widget：待绑定滚轮的控件，其子控件会被递归处理。
        返回：
            无返回值。
        """
        # 控件已有滚轮绑定时不覆盖, 例如自带滚动行为的列表类控件。
        if not widget.bind("<MouseWheel>"):
            widget.bind("<MouseWheel>", self._audio_wheel)
        for child in widget.winfo_children():
            self._bind_audio_wheel(child)

    def _audio_wheel(self, event):
        """按滚轮方向滚动左栏画布。

        参数：
            self：当前串口页面实例，用于滚动左栏画布。
            event：Tk 滚轮事件，delta 为正表示向上滚动。
        返回：
            无返回值。
        """
        self._audio_canvas.yview_scroll(-int(event.delta / 120), "units")

    def _build_audio_ctrl(self, parent):
        """构建音量、增益、录音和播放控制区。

        参数：
            self：当前串口页面实例，用于保存控制区控件状态。
            parent：承载音频控制区的父级Tk容器。
        返回：
            无返回值。
        """

        def labelframe(parent, text):
            f = tk.LabelFrame(parent, text=text, bg=PANEL_BG, fg=FG_COLOR,
                              bd=1, relief=tk.GROOVE,
                              highlightbackground=ENTRY_BORDER,
                              highlightthickness=1,
                              font=F_BODY_B,
                              labelanchor="nw", padx=SP_3, pady=SP_2)
            f.pack(fill=tk.X, pady=(0, SP_2))
            return f

        # ── 音量区 ──
        vf = labelframe(parent, "音量")
        self._vol_val_var = tk.IntVar(value=50)
        # 大号数值显示
        self._vol_val_lbl = tk.Label(vf, textvariable=self._vol_val_var,
                                     bg=PANEL_BG, fg=SEND_BG,
                                     font=F_HUGE, width=3)
        self._vol_val_lbl.pack(pady=(0, SP_1))
        # 滑动条: 拖动只更新数字, 松手才发送
        self._vol_scale = ttk.Scale(vf, from_=0, to=100, orient=tk.HORIZONTAL,
                                     variable=self._vol_val_var,
                                     style="Vol.Horizontal.TScale",
                                     command=lambda v: self._vol_val_var.set(int(float(v))))
        self._vol_scale.set(50)
        self._vol_scale.pack(fill=tk.X, pady=(2, 0))
        self._vol_scale.bind("<ButtonRelease-1>", lambda _e: self._vol_apply())

        # ── 增益区 (MIC / AEC, 0..19, level 4 = 0dB) ──
        gf = labelframe(parent, "增益 (MIC / AEC  0~19, 4=0dB)")
        self._mic_var = tk.IntVar(value=4)
        self._aec_var = tk.IntVar(value=4)
        self._gain_scale(gf, "MIC", self._mic_var)
        self._gain_scale(gf, "AEC", self._aec_var)

        # ── 音量曲线区 (0x0204 曲线类型 + 参数 + 预览图) ──
        self._build_curve_ctrl(parent)

        # ── 唤醒灵敏度区 (0x041E 唤醒词/命令词两路偏移 ±10.0, 叠加在 US673 默认阈值上) ──
        self._build_sens_ctrl(parent)

        self._build_record_ctrl(parent)

    def _build_sens_ctrl(self, parent):
        """构建唤醒灵敏度偏移区: 唤醒词/命令词两路滑动条、下发按钮、下发状态和实际阈值说明。

        参数：
            self：当前串口页面实例，用于保存唤醒灵敏度控件和下发状态。
            parent：承载唤醒灵敏度区的父级Tk容器。
        返回：
            无返回值。
        """
        # card承载两路灵敏度偏移滑动条、下发按钮、下发状态和实际阈值说明。
        card = tk.LabelFrame(
            parent,
            text=f"唤醒灵敏度 (0x{self.KWS_SENS_CMD:04X}, 偏移 ±{self.KWS_SENS_LIMIT:g}, 步进 0.1)",
            bg=PANEL_BG,
            fg=FG_COLOR,
            bd=1,
            relief=tk.GROOVE,
            highlightbackground=ENTRY_BORDER,
            highlightthickness=1,
            font=F_BODY_B,
            labelanchor="nw",
            padx=SP_3,
            pady=SP_2,
        )
        card.pack(fill=tk.X, pady=(0, SP_2))

        # sens_wakeup_var/sens_cmd_var分别保存唤醒词、命令词的待下发偏移, 单位为0.1的整数倍。
        self._sens_wakeup_var = tk.DoubleVar(value=0.0)
        self._sens_cmd_var = tk.DoubleVar(value=0.0)
        # sens_state_var只反映本工具最近一次下发结果, 固件没有读回灵敏度的命令。
        self._sens_state_var = tk.StringVar(value="待下发")
        # sens_actual_var显示两路偏移叠加US673默认阈值后的实际阈值, 避免把偏移误当成绝对阈值。
        self._sens_actual_var = tk.StringVar(value="")

        # sens_scale_wakeup/sens_scale_cmd分别是唤醒词、命令词的偏移滑动条。
        self._sens_scale_wakeup = self._sens_scale_row(card, "唤醒词", self._sens_wakeup_var)
        self._sens_scale_cmd = self._sens_scale_row(card, "命令词", self._sens_cmd_var)

        # row承载下发按钮和下发状态。
        row = tk.Frame(card, bg=PANEL_BG)
        row.pack(fill=tk.X, pady=(SP_1, 0))
        self._sens_apply_btn = tk.Button(row, text="下发", command=self._sens_apply,
                                         bg=BTN_BG, fg=BTN_FG, activebackground=BTN_ACTIVE,
                                         activeforeground=BTN_FG, relief=tk.FLAT, bd=0,
                                         highlightthickness=0, cursor="hand2", width=6)
        self._sens_apply_btn.pack(side=tk.LEFT)
        self._hover_button(self._sens_apply_btn, BTN_BG, BTN_ACTIVE)
        tk.Label(row, textvariable=self._sens_state_var, bg=PANEL_BG, fg=MUTED_FG,
                 font=F_BODY).pack(side=tk.RIGHT)

        # 说明偏移与 US673 默认阈值的叠加关系, 避免把偏移误当成绝对阈值。
        tk.Label(card, textvariable=self._sens_actual_var,
                 bg=PANEL_BG, fg=MUTED_FG, font=F_BODY,
                 anchor="w").pack(fill=tk.X, pady=(SP_1, 0))
        self._sens_refresh_actual()

    def _sens_scale_row(self, parent, name, var):
        """构建一路灵敏度偏移滑动条行: 名称 + 一位小数数值 + 滑动条(±10.0), 拖动只改数值不下发。

        参数：
            self：当前串口页面实例，用于绑定滑动条回调。
            parent：承载该路滑动条行的父级Tk容器。
            name：该路名称，取值为“唤醒词”或“命令词”。
            var：该路偏移变量，保存当前待下发的偏移值。
        返回：
            该路滑动条控件。
        """
        # row承载该路偏移的名称、当前值和滑动条。
        row = tk.Frame(parent, bg=PANEL_BG)
        row.pack(fill=tk.X, pady=(0, SP_1))
        tk.Label(row, text=name, bg=PANEL_BG, fg=MUTED_FG,
                 font=F_BODY, width=5, anchor="w").pack(side=tk.LEFT)
        tk.Label(row, textvariable=var, bg=PANEL_BG, fg=SEND_BG,
                 font=F_BODY_B, width=5).pack(side=tk.LEFT)
        # sens_scale拖动只更新该路偏移数值并标记待下发, 点击下发按钮才发送, 避免拖动过程中连续下发。
        sc = ttk.Scale(row, from_=-self.KWS_SENS_LIMIT, to=self.KWS_SENS_LIMIT,
                       orient=tk.HORIZONTAL, style="Vol.Horizontal.TScale",
                       command=lambda v, dv=var: self._sens_slider_changed(dv, v))
        sc.set(0.0)
        sc.pack(side=tk.LEFT, fill=tk.X, expand=True, padx=(SP_1, SP_2))
        return sc

    def _sens_slider_changed(self, var, value):
        """拖动任一路灵敏度偏移滑动条时更新该路偏移数值、实际阈值并标记为待下发。

        参数：
            self：当前串口页面实例，用于刷新下发状态和实际阈值。
            var：该路滑动条对应的偏移变量，取整到0.1后回写。
            value：ttk.Scale 传入的当前滑动值，浮点字符串。
        返回：
            无返回值。
        """
        var.set(round(float(value), 1))
        # 偏移被改动但尚未发送, 状态回到待下发, 等待 0x841E 回包再刷新。
        self._sens_state_var.set("待下发")
        self._sens_refresh_actual()

    def _sens_refresh_actual(self):
        """按两路偏移与US673默认阈值刷新实际阈值说明行。

        参数：
            self：当前串口页面实例，用于读取两路偏移和刷新说明文本。
        返回：
            无返回值。
        """
        # wakeup/cmd分别是叠加默认阈值后的唤醒词、命令词实际阈值。
        wakeup = self.KWS_SENS_WAKEUP_THRED + self._sens_wakeup_var.get()
        cmd = self.KWS_SENS_CMD_THRED + self._sens_cmd_var.get()
        self._sens_actual_var.set(
            f"US673 默认阈值: 唤醒词 {self.KWS_SENS_WAKEUP_THRED:g} / 命令词 {self.KWS_SENS_CMD_THRED:g}"
            f"  ->  实际阈值: 唤醒词 {wakeup:.1f} / 命令词 {cmd:.1f}")

    def _sens_apply(self):
        """下发当前唤醒词与命令词两路灵敏度偏移。

        参数：
            self：当前串口页面实例，用于读取两路偏移并发送 AT 帧。
        返回：
            无返回值。
        """
        # wakeup_01/cmd_01分别是按0.1为单位取整后的两路偏移, 与固件的单字节有符号数对齐。
        wakeup_01 = int(round(self._sens_wakeup_var.get() * self.KWS_SENS_SCALE))
        cmd_01 = int(round(self._sens_cmd_var.get() * self.KWS_SENS_SCALE))
        # 任一路偏移超出 ±10.0 时提示并放弃下发, 与固件范围校验保持一致。
        if not (-100 <= wakeup_01 <= 100 and -100 <= cmd_01 <= 100):
            messagebox.showwarning(
                "灵敏度偏移超出范围",
                f"两路偏移都必须在 ±{self.KWS_SENS_LIMIT:g} 之间",
                parent=self)
            return
        # 协议为唤醒词、命令词各一字节有符号数, 负数由 struct 按补码写入。
        self._tx(self._at_frame(self.KWS_SENS_CMD, struct.pack(">bb", wakeup_01, cmd_01)), True)

    def _build_record_ctrl(self, parent):
        """构建录音服务、双通道模式和WAV播放控件。

        参数：
            self：当前串口页面实例，用于保存录音页控件和状态变量。
            parent：承载录音控制区域的父级Tk容器。
        返回：
            无返回值。
        """
        # card承载局域网录音和WAV播放的全部控件。
        card = tk.LabelFrame(
            parent,
            text="局域网录音 / WAV播放",
            bg=PANEL_BG,
            fg=FG_COLOR,
            bd=1,
            relief=tk.GROOVE,
            highlightbackground=ENTRY_BORDER,
            highlightthickness=1,
            font=F_BODY_B,
            labelanchor="nw",
            padx=SP_3,
            pady=SP_2,
        )
        card.pack(fill=tk.X)
        self._record_wifi_var = tk.StringVar(value="test1 未连接")  # 显示固定测试热点连接状态
        self._record_ip_var = tk.StringVar(value="--")  # 显示设备当前IPv4地址
        self._record_conn_var = tk.StringVar(value="未连接")  # 显示WebSocket连接状态
        self._record_mode_var = tk.IntVar(value=1)  # 保存用户选择的双通道录音模式
        self._record_state_var = tk.StringVar(value="空闲")  # 显示设备录音生命周期状态
        self._record_file_var = tk.StringVar(value="--")  # 显示本轮录音文件名称和完整性
        self._record_metrics_var = tk.StringVar(
            value="帧 0 · PCM 0 B · 序号缺失 0 · 不完整 0"
        )  # 显示录音帧数、速率和丢包指标
        self._record_detail_var = tk.StringVar(value="等待设备状态")  # 显示设备返回的详细状态
        self._play_file_var = tk.StringVar(
            value="未选择 WAV（16bit/单声道，自动转16kHz）"
        )  # 显示用户选择的源WAV信息
        self._play_state_var = tk.StringVar(value="未播放")  # 显示WAV播放和HTTP服务状态
        self._play_loop_var = tk.BooleanVar(value=False)  # 保存本次播放是否循环

        # status承载固定测试热点状态和设备IP。
        status = tk.Frame(card, bg=PANEL_BG)
        status.pack(fill=tk.X, pady=(0, SP_1))
        tk.Label(
            status,
            textvariable=self._record_wifi_var,
            bg=PANEL_BG,
            fg=MUTED_FG,
            anchor="w",
        ).pack(side=tk.LEFT, fill=tk.X, expand=True)
        tk.Label(
            status,
            text="设备 IP:",
            bg=PANEL_BG,
            fg=MUTED_FG,
        ).pack(side=tk.LEFT)
        tk.Label(
            status,
            textvariable=self._record_ip_var,
            bg=PANEL_BG,
            fg=FG_COLOR,
        ).pack(side=tk.LEFT, padx=(SP_1, 0))

        # modes承载两个录音通道组合的单选按钮。
        modes = tk.Frame(card, bg=PANEL_BG)
        modes.pack(fill=tk.X, pady=(0, SP_1))
        self._record_mode_buttons = []  # 保存模式按钮，录音期间统一禁用
        # text是模式显示名称，value是下发给设备的模式编号。
        for text, value in (
            ("模式1  MIC_RAW + AEC_REF", 1),
            ("模式2  MIC_RAW + AEC_OUT", 2),
        ):
            # button表示当前模式对应的单选控件。
            button = tk.Radiobutton(
                modes,
                text=text,
                variable=self._record_mode_var,
                value=value,
                bg=PANEL_BG,
                fg=FG_COLOR,
                selectcolor=ENTRY_BG,
                activebackground=PANEL_BG,
                activeforeground=FG_COLOR,
            )
            button.pack(side=tk.LEFT, padx=(0, SP_2))
            self._record_mode_buttons.append(button)

        # actions承载进入、开始、停止和退出录音按钮。
        actions = tk.Frame(card, bg=PANEL_BG)
        actions.pack(fill=tk.X, pady=(0, SP_1))
        # text是按钮显示名称，command是对应的录音控制回调。
        for text, command in (
            ("进入", self._record_enter),
            ("开始", self._record_start),
            ("停止", self._record_stop),
            ("退出", self._record_exit),
        ):
            tk.Button(
                actions,
                text=text,
                command=command,
                bg=BTN_BG,
                fg=BTN_FG,
                relief=tk.FLAT,
                bd=0,
                width=7,
            ).pack(side=tk.LEFT, padx=(0, SP_1))
        tk.Label(
            actions,
            textvariable=self._record_state_var,
            bg=PANEL_BG,
            fg=SEND_BG,
            anchor="w",
        ).pack(side=tk.LEFT, fill=tk.X, expand=True)

        # play承载WAV选择、循环开关和播放控制。
        play = tk.Frame(card, bg=PANEL_BG)
        play.pack(fill=tk.X)
        tk.Button(
            play,
            text="选择单声道 WAV",
            command=self._record_choose_wav,
            bg=BTN_BG,
            fg=BTN_FG,
            relief=tk.FLAT,
            bd=0,
        ).pack(side=tk.LEFT)
        tk.Label(
            play,
            textvariable=self._play_file_var,
            bg=PANEL_BG,
            fg=FG_COLOR,
            anchor="w",
        ).pack(side=tk.LEFT, fill=tk.X, expand=True, padx=SP_1)
        tk.Checkbutton(
            play,
            text="循环",
            variable=self._play_loop_var,
            bg=PANEL_BG,
            fg=FG_COLOR,
            selectcolor=ENTRY_BG,
            activebackground=PANEL_BG,
            activeforeground=FG_COLOR,
        ).pack(side=tk.LEFT)
        tk.Button(
            play,
            text="播放",
            command=self._record_play,
            bg=SEND_BG,
            fg="#1a1a1a",
            relief=tk.FLAT,
            bd=0,
            width=6,
        ).pack(side=tk.LEFT, padx=SP_1)
        tk.Button(
            play,
            text="停止",
            command=self._record_stop_play,
            bg=BTN_BG,
            fg=BTN_FG,
            relief=tk.FLAT,
            bd=0,
            width=6,
        ).pack(side=tk.LEFT)

    def _gain_scale(self, parent, name, var):
        """增益滑条一行: 名称 + 数值 + 滑条(0~19), 松手下发。"""
        row = tk.Frame(parent, bg=PANEL_BG)
        row.pack(fill=tk.X, pady=(0, SP_2))
        tk.Label(row, text=name, bg=PANEL_BG, fg=FG_COLOR,
                 font=F_BODY_B, width=4).pack(side=tk.LEFT)
        lbl = tk.Label(row, textvariable=var, bg=PANEL_BG, fg=SEND_BG,
                       font=F_VALUE, width=3)
        lbl.pack(side=tk.LEFT, padx=(SP_1, SP_2))
        sc = ttk.Scale(row, from_=0, to=19, orient=tk.HORIZONTAL,
                       variable=var, style="Vol.Horizontal.TScale",
                       command=lambda v: var.set(int(float(v))))
        sc.set(var.get())
        sc.pack(side=tk.LEFT, fill=tk.X, expand=True)
        sc.bind("<ButtonRelease-1>", lambda _e: self._gain_apply())

    def _build_curve_ctrl(self, parent):
        """构建音量曲线区: 类型选择、参数输入、下发按钮和曲线预览图。

        参数：
            self：当前串口页面实例，用于保存曲线控件和待下发参数。
            parent：承载音量曲线区的父级Tk容器。
        返回：
            无返回值。
        """

        def param_cell(box, row, col, name, name_width, var):
            """在参数网格的指定位置放一个"参数名 + 输入框"单元格。

            参数：
                box：承载参数单元格的父级 Frame。
                row：网格行号。
                col：网格列号。
                name：参数名或音量档位标签。
                name_width：参数名标签宽度(字符数)。同一参数区传同一个值, 各列输入框才会对齐;
                    该值需能容纳本参数区最长的参数名, 中文字按两个字符宽占用。
                var：与输入框绑定的字符串变量。
            返回：
                已创建的输入框控件。
            """
            # cell是当前参数对应的单元格容器。
            cell = tk.Frame(box, bg=PANEL_BG)
            cell.grid(row=row, column=col, sticky="ew", padx=(0, SP_2), pady=2)
            tk.Label(cell, text=name, bg=PANEL_BG, fg=MUTED_FG, font=F_BODY,
                     width=name_width, anchor="w").pack(side=tk.LEFT)
            # entry承载用户输入的 dB 数值。
            entry = tk.Entry(cell, textvariable=var, width=8, bg=ENTRY_BG, fg=FG_COLOR,
                             insertbackground=FG_COLOR, relief=tk.FLAT,
                             highlightthickness=1, highlightbackground=ENTRY_BORDER,
                             highlightcolor=ENTRY_BORDER_FOCUS)
            entry.pack(side=tk.LEFT, fill=tk.X, expand=True)
            return entry

        # card承载曲线类型、参数输入、下发按钮和预览图。
        card = tk.LabelFrame(
            parent,
            text="音量曲线 (0x0204)",
            bg=PANEL_BG,
            fg=FG_COLOR,
            bd=1,
            relief=tk.GROOVE,
            highlightbackground=ENTRY_BORDER,
            highlightthickness=1,
            font=F_BODY_B,
            labelanchor="nw",
            padx=SP_3,
            pady=SP_2,
        )
        card.pack(fill=tk.X, pady=(0, SP_2))

        # top承载曲线类型下拉框、下发按钮和下发状态。
        top = tk.Frame(card, bg=PANEL_BG)
        top.pack(fill=tk.X)
        tk.Label(top, text="曲线类型", bg=PANEL_BG, fg=FG_COLOR,
                 font=F_BODY_B).pack(side=tk.LEFT)
        self._curve_label_var = tk.StringVar(
            value=self.VOL_CURVE_LABELS[self.VOL_CURVE_TYPE_DEFAULT])
        self._curve_combo = ttk.Combobox(top, textvariable=self._curve_label_var,
                                         values=list(self.VOL_CURVE_LABELS),
                                         state="readonly", width=10,
                                         style="Dark.TCombobox")
        self._curve_combo.pack(side=tk.LEFT, padx=(SP_1, SP_2))
        self._curve_combo.bind("<<ComboboxSelected>>",
                               lambda _e: self._curve_type_changed())
        self._curve_apply_btn = tk.Button(top, text="下发曲线", command=self._curve_apply,
                                          bg=BTN_BG, fg=BTN_FG, activebackground=BTN_ACTIVE,
                                          activeforeground=BTN_FG, relief=tk.FLAT, bd=0,
                                          highlightthickness=0, cursor="hand2", width=8)
        self._curve_apply_btn.pack(side=tk.LEFT)
        self._hover_button(self._curve_apply_btn, BTN_BG, BTN_ACTIVE)
        # curve_state_var只反映本工具当前待下发的曲线, 固件没有读回曲线的命令。
        self._curve_state_var = tk.StringVar(value="待下发")
        tk.Label(top, textvariable=self._curve_state_var, bg=PANEL_BG, fg=MUTED_FG,
                 font=F_BODY).pack(side=tk.RIGHT)

        # body承载左侧参数输入区和右侧曲线预览图。
        body = tk.Frame(card, bg=PANEL_BG)
        body.pack(fill=tk.X, pady=(SP_1, 0))
        # params承载按曲线类型切换的三个参数输入区。
        params = tk.Frame(body, bg=PANEL_BG)
        params.pack(side=tk.LEFT, fill=tk.BOTH, expand=True)

        # 默认曲线不带参数, 只显示说明。
        self._curve_default_box = tk.Frame(params, bg=PANEL_BG)
        tk.Label(self._curve_default_box,
                 text="使用模组内置默认音量表，下发后清除模组中保存的曲线",
                 bg=PANEL_BG, fg=MUTED_FG, font=F_BODY).pack(anchor="w")

        # 对数曲线参数: 最大 dB、最小 dB、系数 K。
        self._curve_log_box = tk.Frame(params, bg=PANEL_BG)
        self._curve_log_vars = [tk.StringVar(value="%.2f" % (v / 100.0))
                                for v in self.VOL_CURVE_LOG_DEFAULT]
        for col, name in enumerate(("最大dB", "最小dB", "系数K")):
            # 参数名中英混排, 6 个字符宽才能完整显示"最大dB"/"最小dB"而不被截断。
            param_cell(self._curve_log_box, 0, col, name, 6, self._curve_log_vars[col])

        # 自定义曲线参数: 音量 1、10...100 共 11 个采样点。
        self._curve_custom_box = tk.Frame(params, bg=PANEL_BG)
        self._curve_custom_vars = [tk.StringVar(value="%.2f" % (v / 100.0))
                                   for v in self.VOL_CURVE_POINTS_DEFAULT]
        for index, vol in enumerate(self.VOL_CURVE_POINT_VOLS):
            param_cell(self._curve_custom_box, index // 4, index % 4, "v%d" % vol,
                       5, self._curve_custom_vars[index])

        # 曲线预览图: 横轴音量 0~100, 纵轴 dB。
        self._curve_canvas = tk.Canvas(body, width=430, height=150, bg=ENTRY_BG,
                                       highlightthickness=1,
                                       highlightbackground=ENTRY_BORDER)
        self._curve_canvas.pack(side=tk.RIGHT, padx=(SP_2, 0))

        # 任一参数被修改都立即重绘预览图, 保证图上的值就是待下发值。
        for var in self._curve_log_vars + self._curve_custom_vars:
            var.trace_add("write", lambda *_a: self._curve_edited())
        self._curve_type_changed()

    def _curve_type_changed(self):
        """曲线类型变化时切换参数输入区并重绘预览图。

        参数：
            self：当前串口页面实例，用于读取当前类型并更新参数区。
        返回：
            无返回值。
        """
        ctype = self.VOL_CURVE_LABELS.index(self._curve_label_var.get())
        # 三个参数区先全部隐藏, 再按当前类型显示其中对应的一个。
        self._curve_default_box.pack_forget()
        self._curve_log_box.pack_forget()
        self._curve_custom_box.pack_forget()
        # 类型 0 使用模组内置音量表, 没有参数。
        if ctype == self.VOL_CURVE_TYPE_DEFAULT:
            self._curve_default_box.pack(anchor="w")
        # 类型 1 使用对数曲线, 参数为最大 dB、最小 dB、系数 K。
        elif ctype == self.VOL_CURVE_TYPE_LOG:
            self._curve_log_box.pack(anchor="w")
        # 类型 2 使用自定义曲线, 参数为 11 个采样点。
        else:
            self._curve_custom_box.pack(anchor="w")
        # 类型切换后待下发内容已经变化。
        self._curve_state_var.set("待下发")
        self._curve_redraw()

    def _curve_edited(self):
        """曲线参数输入变化: 标记为待下发并重绘预览图。

        参数：
            self：当前串口页面实例，用于更新下发状态和草图。
        返回：
            无返回值。
        """
        self._curve_state_var.set("待下发")
        self._curve_redraw()

    def _build_readonly_value(self, parent, value_var, lines):
        """创建支持鼠标选择和复制的只读状态文本。

        参数：
            self：当前串口页面实例，用于保持控件生命周期。
            parent：承载状态文本的父级 Tk 容器。
            value_var：提供当前显示内容的 StringVar。
            lines：文本控件显示行数。
        返回：
            已创建的只读 Text 控件。
        """
        # value_text显示状态值，并允许选中后使用Ctrl+C复制。
        value_text = tk.Text(
            parent,
            width=42,
            height=lines,
            wrap=tk.WORD,
            bg=CARD_BG,
            fg=FG_COLOR,
            selectbackground=SEL_BG,
            selectforeground=FG_COLOR,
            relief=tk.FLAT,
            bd=0,
            highlightthickness=0,
            font=F_BODY,
            cursor="xterm",
        )

        def sync_value(*_args):
            """仅在内容变化时同步 StringVar，避免无效刷新打断文本选择。

            参数：
                *_args：Tk 变量追踪回调参数，本函数不使用。
            返回：
                无返回值。
            """
            # text表示状态变量当前需要显示的完整文本。
            text = value_var.get()
            # 控件内容未变化时保留用户当前选择区域。
            if value_text.get("1.0", "end-1c") == text:
                return
            value_text.config(state=tk.NORMAL)
            value_text.delete("1.0", tk.END)
            value_text.insert("1.0", text)
            value_text.config(state=tk.DISABLED)

        sync_value()
        value_var.trace_add("write", sync_value)
        return value_text

    def _build_audio_state(self, parent):
        """构建设备音量、增益、录音和播放状态区。

        参数：
            self：当前串口页面实例，用于绑定设备状态变量。
            parent：承载设备状态区域的父级Tk容器。
        返回：
            无返回值。
        """
        card = tk.LabelFrame(parent, text="设备状态", bg=CARD_BG, fg=FG_COLOR,
                             bd=1, relief=tk.GROOVE,
                             highlightbackground=ENTRY_BORDER,
                             highlightthickness=1,
                             font=F_BODY_B,
                             labelanchor="nw", padx=SP_4, pady=SP_3)
        card.pack(fill=tk.X)

        # 刷新按钮: 主动查询音量 (gain 固件无查询命令, 仅音量可主动取)
        self._audio_refresh_btn = tk.Button(
            card, text="刷新", command=self._audio_query_all,
            bg=BTN_BG, fg=BTN_FG, activebackground=BTN_ACTIVE,
            activeforeground=BTN_FG, relief=tk.FLAT, bd=0,
            highlightthickness=0, cursor="hand2", width=6)
        self._audio_refresh_btn.pack(anchor="e", pady=(0, SP_2))
        self._hover_button(self._audio_refresh_btn, BTN_BG, BTN_ACTIVE)

        # 状态行: 标签 + 值, 用 StringVar 便于回包更新
        self._st_vol_var = tk.StringVar(value="--")
        self._st_mic_var = tk.StringVar(value="--")
        self._st_aec_var = tk.StringVar(value="--")
        for label, var in (("音量", self._st_vol_var),
                           ("MIC 增益", self._st_mic_var),
                           ("AEC 增益", self._st_aec_var)):
            r = tk.Frame(card, bg=CARD_BG)
            r.pack(fill=tk.X, pady=5)
            tk.Label(r, text=label, bg=CARD_BG, fg=MUTED_FG,
                     font=F_BODY, width=8, anchor="w").pack(side=tk.LEFT)
            self._build_readonly_value(r, var, 1).pack(side=tk.LEFT, fill=tk.X, expand=True)

        # rec承载录音连接、文件、采集、播放和设备详情。
        rec = tk.LabelFrame(
            parent,
            text="录音指标",
            bg=CARD_BG,
            fg=FG_COLOR,
            bd=1,
            relief=tk.GROOVE,
            highlightbackground=ENTRY_BORDER,
            highlightthickness=1,
            font=F_BODY_B,
            labelanchor="nw",
            padx=SP_3,
            pady=SP_2,
        )
        rec.pack(fill=tk.BOTH, expand=True, pady=(SP_2, 0))
        # label是指标名称，var是显示值变量，lines是文本显示行数。
        for label, var, lines in (
            ("连接", self._record_conn_var, 1),
            ("文件", self._record_file_var, 2),
            ("采集", self._record_metrics_var, 3),
            ("播放", self._play_state_var, 1),
            ("设备", self._record_detail_var, 3),
        ):
            # row承载当前一项指标的名称和值。
            row = tk.Frame(rec, bg=CARD_BG)
            row.pack(fill=tk.X, pady=4)
            tk.Label(
                row,
                text=label,
                width=5,
                anchor="nw",
                bg=CARD_BG,
                fg=MUTED_FG,
            ).pack(side=tk.LEFT)
            self._build_readonly_value(row, var, lines).pack(
                side=tk.LEFT,
                fill=tk.X,
                expand=True,
            )

    # ---- 音频页: 下发 ----
    def _vol_apply(self):
        """松手时下发当前音量滑块值。"""
        self._tx(self._at_frame(self.VOL_SET_CMD, bytes([int(self._vol_val_var.get())])), True)

    def _voice_param_payload(self):
        """编码MIC、AEC增益、默认RMS参数和曲线区当前选择。

        参数：
            self：当前串口页面实例，用于读取增益控件和默认RMS参数。
        返回：
            符合0x0204大端布局的二进制负载。
        """
        # ctype是曲线类型, params是dB×100曲线参数, 类型0不带参数。
        ctype, params = self._curve_parse()
        # payload是固定字段部分: 两个浮点增益、RMS参数和曲线类型。
        payload = struct.pack(
            ">ffBiiiB",
            float(self._mic_var.get()),
            float(self._aec_var.get()),
            self.RMS_TYPE_DEFAULT,
            self.RMS_P1_DEFAULT,
            self.RMS_P2_DEFAULT,
            self.RMS_P3_DEFAULT,
            ctype,
        )
        # 对数曲线追加max、min、k, 自定义曲线追加11个采样点。
        if params:
            payload += struct.pack(">%di" % len(params), *params)
        return payload

    def _gain_apply(self):
        """下发当前MIC、AEC增益、默认RMS参数和曲线区当前选择。

        参数：
            self：当前串口页面实例，用于读取参数并发送AT帧。
        返回：
            无返回值。
        """
        # payload是0x0204的完整负载, 其中曲线段来自曲线区当前选择。
        try:
            payload = self._voice_param_payload()
        except ValueError as exc:
            # exc是曲线输入框解析失败原因, 提示后不下发。
            messagebox.showwarning("音量曲线参数无效", str(exc), parent=self)
            return
        self._tx(self._at_frame(self.VOICE_PARAM_SET_CMD, payload), True)

    def _curve_parse(self):
        """解析曲线区输入, 得到曲线类型和dB×100参数。

        参数：
            self：当前串口页面实例，用于读取曲线类型和参数输入框。
        返回：
            (曲线类型, 参数元组)，参数单位为dB×100；类型0返回空元组。
        异常：
            ValueError：输入不是数字或超出 -1.00dB 上限。
        """
        # ctype是下拉框显示名反查出的协议类型编号。
        ctype = self.VOL_CURVE_LABELS.index(self._curve_label_var.get())
        # 类型0不带参数, 直接返回。
        if ctype == self.VOL_CURVE_TYPE_DEFAULT:
            return ctype, ()
        # 类型1读取对数参数, 类型2读取11个采样点。
        if ctype == self.VOL_CURVE_TYPE_LOG:
            vars_ = self._curve_log_vars
        else:
            vars_ = self._curve_custom_vars
        # values收集输入框换算出的dB×100参数值。
        values = []
        for index, var in enumerate(vars_):
            text = var.get().strip()
            try:
                value = int(round(float(text) * 100))
            except ValueError:
                raise ValueError("第 %d 个参数不是数字: %s" % (index + 1, text))
            values.append(value)
        # 类型1只对最大、最小 dB 判断上限, 系数 K 不代表电平。
        if ctype == self.VOL_CURVE_TYPE_LOG:
            checked = values[:2]
        else:
            checked = values
        # 超过 -1.00dB 的档位会被模组截断, 这里直接拦截, 避免下发结果与预览不一致。
        for value in checked:
            if value > self.VOL_CURVE_DB_LIMIT:
                raise ValueError("参数 %.2f dB 超过上限 %.2f dB（模组最大增益 14602）"
                                 % (value / 100.0, self.VOL_CURVE_DB_LIMIT / 100.0))
        # 对数曲线要求最小 dB 不高于最大 dB。
        if ctype == self.VOL_CURVE_TYPE_LOG and values[1] > values[0]:
            raise ValueError("最小 dB 不能高于最大 dB")
        # 对数曲线的系数不能为负数。
        if ctype == self.VOL_CURVE_TYPE_LOG and values[2] < 0:
            raise ValueError("系数 K 不能为负数")
        return ctype, tuple(values)

    def _curve_db_points(self, ctype, params):
        """按曲线类型生成0~100档位的dB值, 换算方式与US673固件一致。

        参数：
            self：当前串口页面实例。
            ctype：曲线类型，1对数曲线、2自定义曲线。
            params：dB×100参数，对数型为max、min、k，自定义型为11个采样点。
        返回：
            长度101的dB列表，下标为音量档位，档位0为静音。
        """
        # 档位0是静音, 图上按可显示的最低电平处理。
        points = [-70.0]
        # 对数曲线: 归一化档位后取对数插值。
        if ctype == self.VOL_CURVE_TYPE_LOG:
            max_db = params[0] / 100.0
            min_db = params[1] / 100.0
            k = params[2] / 100.0
            for vol in range(1, 101):
                # 最高档位直接取曲线上限, 避开浮点误差。
                if vol >= 100:
                    db = max_db
                else:
                    t = (vol - 1) / 99.0
                    # 系数为0时对数公式退化为线性插值。
                    if k <= 0:
                        f = t
                    else:
                        f = math.log1p(k * t) / math.log1p(k)
                    db = min_db + f * (max_db - min_db)
                points.append(db)
            return points
        # 自定义曲线: 在相邻两个采样点之间线性插值。
        for vol in range(1, 101):
            index = vol // 10
            # 最高档位直接取最后一个采样点。
            if index >= 10:
                db = params[10] / 100.0
            else:
                v0 = 1 if index == 0 else index * 10
                v1 = (index + 1) * 10
                p0 = params[index] / 100.0
                p1 = params[index + 1] / 100.0
                db = p0 + (p1 - p0) * (vol - v0) / (v1 - v0)
            points.append(db)
        return points

    def _curve_redraw(self):
        """重绘曲线预览图, 图上显示的始终是本工具待下发的曲线值。

        参数：
            self：当前串口页面实例，用于读取曲线参数并绘制到画布。
        返回：
            无返回值。
        """
        # cv是曲线预览画布。
        cv = self._curve_canvas
        cv.delete("all")
        # width/height是画布尺寸, left/right/top/bottom是绘图区内边距。
        width = int(cv.cget("width"))
        height = int(cv.cget("height"))
        left = 34
        right = 10
        top = 10
        bottom = 18
        # 纵轴显示范围: 0dB ~ -70dB。
        db_top = 0.0
        db_bottom = -70.0

        def x_of(vol):
            """把音量档位映射到画布横坐标。"""
            return left + (width - left - right) * vol / 100.0

        def y_of(db):
            """把dB映射到画布纵坐标, 超出显示范围时贴边显示。"""
            value = max(min(db, db_top), db_bottom)
            return top + (height - top - bottom) * (db_top - value) / (db_top - db_bottom)

        # 纵向刻度: 每10dB一条横线。
        for db in range(0, -71, -10):
            y = y_of(db)
            cv.create_line(left, y, width - right, y, fill="#3a3f40")
            cv.create_text(left - 4, y, text=str(db), anchor="e",
                           fill=MUTED_FG, font=(FONT_UI, 8))
        # 横向刻度: 音量0/20/40/60/80/100。
        for vol in range(0, 101, 20):
            x = x_of(vol)
            cv.create_line(x, top, x, height - bottom, fill="#3a3f40")
            cv.create_text(x, height - bottom + 7, text=str(vol),
                           fill=MUTED_FG, font=(FONT_UI, 8))
        # 上限线: 模组最大增益14602对应 -1.00dB, 曲线不得超过。
        y_limit = y_of(self.VOL_CURVE_DB_LIMIT / 100.0)
        cv.create_line(left, y_limit, width - right, y_limit,
                       fill="#e0a030", dash=(4, 3))
        cv.create_text(width - right - 2, y_limit - 8, text="上限 -1.00dB", anchor="e",
                       fill="#e0a030", font=(FONT_UI, 8))
        # 参数非法时只提示, 不绘制曲线。
        try:
            ctype, params = self._curve_parse()
        except ValueError as exc:
            cv.create_text((left + width - right) / 2, (top + height - bottom) / 2,
                           text="参数无效: %s" % exc, fill="#e0a030", font=F_BODY)
            return
        # 类型0使用模组内置音量表, 没有曲线可画。
        if ctype == self.VOL_CURVE_TYPE_DEFAULT:
            cv.create_text((left + width - right) / 2, (top + height - bottom) / 2,
                           text="使用模组内置默认音量表", fill=MUTED_FG, font=F_BODY)
            return
        # points是各档位的dB值, coords是折线顶点坐标。
        points = self._curve_db_points(ctype, params)
        coords = []
        for vol, db in enumerate(points):
            coords.append(x_of(vol))
            coords.append(y_of(db))
        cv.create_line(*coords, fill=SEND_BG, width=2)
        # 自定义曲线标出11个采样点位置。
        if ctype == self.VOL_CURVE_TYPE_CUSTOM:
            for vol in self.VOL_CURVE_POINT_VOLS:
                x = x_of(vol)
                y = y_of(points[vol])
                cv.create_oval(x - 2, y - 2, x + 2, y + 2, fill=SEND_BG, outline="")

    def _curve_apply(self):
        """下发曲线区当前选择: 曲线与MIC/AEC增益同属0x0204, 一并发送。

        参数：
            self：当前串口页面实例，用于校验曲线参数并发送AT帧。
        返回：
            无返回值。
        """
        try:
            self._curve_parse()
        except ValueError as exc:
            # exc是曲线参数解析失败原因, 提示后不下发。
            messagebox.showwarning("音量曲线参数无效", str(exc), parent=self)
            return
        # 复用增益下发入口, 一条0x0204同时携带增益和曲线。
        self._gain_apply()

    def _audio_query_all(self):
        """主动查询设备状态: 目前固件仅音量支持主动获取。"""
        self._tx(self._at_frame(self.VOL_GET_CMD), True)

    def _record_serial_send(self, aid, payload=b""):
        """通过当前主串口同步发送控制器的AT帧。

        参数：
            self：当前串口页面实例，用于访问主串口和发送日志。
            aid：要发送的AT命令字。
            payload：附加在AT帧后的二进制负载。
        返回：
            发送成功返回True；串口不可用、透传升级中或写入异常返回False。
        """
        # 主串口对象必须存在且已连接，同时不得处于US673透传升级中。
        if not (self.ser and self.connected) or self._lota_running:
            return False
        # frame表示控制器请求对应的完整AT帧字节。
        frame = bytes.fromhex(self._at_frame(aid, payload))
        try:
            self.ser.write(frame)
            self._log_tx("PC-TX> " + frame.hex(" ").upper())
            return True
        except Exception as exc:
            # exc表示串口写入失败的原始异常。
            self._log_tx(f"!! 发送失败: {exc}")
            return False

    def _record_serial_ready(self, title):
        """检查录音操作能否独占主串口，并停止旧循环发送线程。

        参数：
            self：当前串口页面实例，用于检查串口和后台任务状态。
            title：检查失败时消息框使用的操作标题。
        返回：
            串口可安全用于录音控制时返回True，否则返回False。
        """
        # 主串口对象必须存在并且当前连接有效。
        if not (self.ser and self.connected):
            messagebox.showwarning(title, "请先在监视页连接 ESP32 串口", parent=self)
            return False
        # 产测、工具、透传升级、桥接或MCU升级任一任务运行时均不能复用主串口。
        if (
            self._factory_running
            or self._tool_running
            or self._lota_running
            or self._passthru_active
            or self._xmodem_running
        ):
            messagebox.showwarning(title, "当前有其它串口或升级任务运行", parent=self)
            return False
        # 通用循环发送正在运行时先停止，避免相同命令字回包被错误消费。
        if self.loop_flag.is_set():
            self.loop_flag.clear()
            self._sync_loop_controls()
        # loop_thread表示需要等待退出的通用循环发送线程。
        loop_thread = self._loop_thread
        # 循环线程对象存在且仍在运行时，最多等待一秒退出。
        if loop_thread and loop_thread.is_alive():
            loop_thread.join(timeout=1.0)
            # 等待后线程仍存活时拒绝启动录音控制。
            if loop_thread.is_alive():
                messagebox.showwarning(title, "循环发送线程尚未退出，请稍后重试", parent=self)
                return False
        return True

    def _record_enter(self):
        """检查串口独占后，在后台进入录音测试模式。

        参数：
            self：当前串口页面实例，用于启动固定热点联网和录音进入动作。
        返回：
            无返回值。
        """
        # 串口不可独占时不启动进入录音流程。
        if not self._record_serial_ready("进入录音"):
            return
        self._record_controller.run(
            "enter",
            self._record_controller.enter,
        )

    def _record_start(self):
        """在后台按当前模式开始录音。

        参数：
            self：当前串口页面实例，用于读取录音模式并启动控制器动作。
        返回：
            无返回值。
        """
        self._record_controller.run(
            "start",
            self._record_controller.start_recording,
            self._record_mode_var.get(),
        )

    def _record_stop(self):
        """在后台停止录音并等待最终统计。

        参数：
            self：当前串口页面实例，用于启动停止录音动作。
        返回：
            无返回值。
        """
        self._record_controller.run(
            "stop",
            self._record_controller.stop_recording,
        )

    def _record_exit(self):
        """在后台有序退出录音、播放、WebSocket和设备服务。

        参数：
            self：当前串口页面实例，用于启动退出动作。
        返回：
            无返回值。
        """
        self._record_controller.run(
            "exit",
            self._record_controller.exit,
        )

    def _record_choose_wav(self):
        """选择源WAV，并在后台完成校验或采样率转换。

        参数：
            self：当前串口页面实例，用于打开文件选择框和启动控制器动作。
        返回：
            无返回值。
        """
        # path表示用户从文件选择框选中的源WAV路径。
        path = filedialog.askopenfilename(
            parent=self,
            title="选择 PCM WAV",
            filetypes=[("WAV 音频", "*.wav")],
        )
        # 用户实际选择文件后才启动后台处理。
        if path:
            self._record_controller.run(
                "select",
                self._record_controller.select_wav,
                path,
            )

    def _record_play(self):
        """在后台启动当前WAV播放。

        参数：
            self：当前串口页面实例，用于读取循环选项并启动播放动作。
        返回：
            无返回值。
        """
        self._record_controller.run(
            "play",
            self._record_controller.play,
            self._play_loop_var.get(),
        )

    def _record_stop_play(self):
        """在后台停止设备播放并释放临时HTTP服务。

        参数：
            self：当前串口页面实例，用于启动停止播放动作。
        返回：
            无返回值。
        """
        self._record_controller.run(
            "stop-play",
            self._record_controller.stop_playback,
        )

    def _drain_record_ui_queue(self):
        """在Tk主线程消费录音控制器事件并更新界面。

        参数：
            self：当前串口页面实例，用于读取事件队列并更新控件状态。
        返回：
            无返回值。
        """
        try:
            while True:
                # item表示控制器投递的一条结构化UI事件。
                item = self._record_ui_queue.get_nowait()
                # kind表示事件类型，决定要更新的界面区域。
                kind = item.get("kind")
                # busy事件用于同步后台录音动作是否正在执行。
                if kind == "busy":
                    self._record_busy = item.get("active", False)
                # wifi事件同时更新连接描述和设备IP。
                elif kind == "wifi":
                    self._record_wifi_var.set(item.get("text", "--"))
                    self._record_ip_var.set(item.get("ip", "--"))
                # connection事件更新WebSocket连接状态。
                elif kind == "connection":
                    self._record_conn_var.set(item.get("text", "--"))
                # record事件更新录音状态、完整性和模式按钮可用性。
                elif kind == "record":
                    # active表示设备当前是否正在录音。
                    active = item.get("active", False)
                    # complete表示停止后的完整性，None表示尚无最终结论。
                    complete = item.get("complete")
                    # 录音活动状态决定基础显示文本。
                    if active:
                        # text表示录音状态区域最终显示的文字。
                        text = "正在录音"
                    else:
                        text = "已停止"
                    # 仅在收到完整性结论后追加完整或缺失提示。
                    if complete is not None:
                        # complete为真表示本轮录音全部质量指标均完整。
                        if complete:
                            text += "（完整）"
                        else:
                            text += "（存在缺失）"
                    self._record_state_var.set(text)
                    # button表示需要随录音状态切换可用性的模式按钮。
                    for button in self._record_mode_buttons:
                        # 录音进行中禁用模式选择，停止后恢复。
                        if active:
                            # button_state表示模式按钮目标状态。
                            button_state = tk.DISABLED
                        else:
                            button_state = tk.NORMAL
                        button.config(state=button_state)
                # file事件显示新建录音文件的名称。
                elif kind == "file":
                    self._record_file_var.set(os.path.basename(item.get("path", "")))
                # file_closed事件显示已关闭文件的名称和完整性。
                elif kind == "file_closed":
                    # name表示已关闭录音文件的基本名称。
                    name = os.path.basename(item.get("path", ""))
                    # 文件完整时显示“完整”，否则显示“不完整”。
                    if item.get("complete"):
                        # suffix表示录音文件的完整性文字。
                        suffix = "完整"
                    else:
                        suffix = "不完整"
                    self._record_file_var.set(f"{name} · {suffix}")
                # metrics事件刷新录音速率、序号、电平及错误统计。
                elif kind == "metrics":
                    # seq表示设备最近一帧录音包序号。
                    seq = item.get("sequence")
                    # peaks保存两个声道的峰值。
                    peaks = item.get("peaks", [0, 0])
                    # rms保存两个声道的均方根电平。
                    rms = item.get("rms", [0, 0])
                    # clips保存两个声道的削波样本数。
                    clips = item.get("clips", [0, 0])
                    # 有有效序号时显示数值，否则显示占位符。
                    if seq is not None:
                        # sequence_text表示界面使用的序号文本。
                        sequence_text = str(seq)
                    else:
                        sequence_text = "--"
                    self._record_metrics_var.set(
                        f"帧 {item.get('frames', 0)} · {item.get('seconds', 0):.2f}s · "
                        f"{item.get('rate', 0) / 1024:.1f}KB/s · 序号 {sequence_text}\n"
                        f"缺失 {item.get('gaps', 0)} · 不完整 {item.get('incomplete', 0)} · "
                        f"设备队列丢帧 {item.get('queue_drops', 0)} · WS错误 {item.get('ws_errors', 0)}\n"
                        f"CH1 peak/rms {peaks[0]}/{rms[0]:.1f} clip {clips[0]} · "
                        f"CH2 peak/rms {peaks[1]}/{rms[1]:.1f} clip {clips[1]}"
                    )
                # state事件显示设备状态，并处理成功的录音模式响应。
                elif kind == "state":
                    # state表示设备返回的当前业务状态快照。
                    state = item.get("state", {})
                    # response表示设备返回的完整RPC响应。
                    response = item.get("response", {})
                    self._record_detail_var.set(
                        json.dumps(
                            state,
                            ensure_ascii=False,
                            separators=(",", ":"),
                        )
                    )
                    # 响应明确成功时才根据命令更新录音状态文字。
                    if response.get("ok"):
                        # command表示本次成功响应对应的RPC命令。
                        command = response.get("command")
                        # label表示该RPC命令对应的界面状态文字。
                        label = {
                            "enter_recording": "已进入录音模式",
                            "configure": "模式配置完成",
                            "exit_recording": "已退出录音模式",
                        }.get(command)
                        # 当前命令有预定义显示文字时才更新界面。
                        if label:
                            self._record_state_var.set(label)
                # play_file事件保存源文件路径并显示转换信息。
                elif kind == "play_file":
                    # info表示源WAV格式、时长和转换采样率信息。
                    info = item.get("info", {})
                    self._play_wav_path = item.get("path", "")
                    # rate_text表示源WAV采样率及可选转换采样率。
                    rate_text = f" · {info.get('sample_rate', 0) / 1000:g}kHz"
                    # 控制器生成过16k副本时追加目标采样率。
                    if info.get("converted_rate"):
                        rate_text += f"→{info['converted_rate'] / 1000:g}kHz"
                    self._play_file_var.set(
                        f"{os.path.basename(self._play_wav_path)} · "
                        f"{info.get('seconds', 0):.1f}s{rate_text}"
                    )
                # play事件更新设备播放状态及循环标记。
                elif kind == "play":
                    # 播放处于活动状态时根据loop区分普通播放和循环播放。
                    if item.get("active"):
                        # loop为真表示设备正在循环播放。
                        if item.get("loop"):
                            # play_text表示播放状态区域最终显示的文字。
                            play_text = "循环播放"
                        else:
                            play_text = "正在播放"
                    else:
                        play_text = "已停止"
                    self._play_state_var.set(play_text)
                # http事件更新临时文件服务监听状态。
                elif kind == "http":
                    self._play_state_var.set("HTTP " + item.get("text", "--"))
                # error事件展示控制器返回的错误信息。
                elif kind == "error":
                    self._record_detail_var.set("错误：" + item.get("message", "未知错误"))
        except queue.Empty:
            pass

    # ---- 音频页: 回包消费 (主线程, 由 _drain_queue 调度) ----
    def _on_audio_state(self, aid, payload):
        """根据回包 aid 更新右侧状态区。"""
        if aid == self.VOL_RSP and payload:
            self._st_vol_var.set(str(payload[0]))
        elif aid == self.VOICE_PARAM_RSP and payload:
            ok = payload[0] == 0x00
            if ok:
                self._st_mic_var.set(str(int(self._mic_var.get())))
                self._st_aec_var.set(str(int(self._aec_var.get())))
                # 0x0204 成功回包同时代表曲线已下发到模组。
                self._curve_state_var.set("已下发")
            else:
                self._st_mic_var.set("失败")
                self._st_aec_var.set("失败")
                # 0x0204 失败回包代表增益和曲线都没有生效。
                self._curve_state_var.set("下发失败")
        elif aid == self.KWS_SENS_RSP and payload:
            # 0x841E 回包首字节为状态: 0 表示成功, 1 表示失败。
            if payload[0] == 0x00:
                self._sens_state_var.set("已下发")
            else:
                self._sens_state_var.set("下发失败")

    def _drain_audio_state_queue(self):
        """排空音频状态队列 (在 _drain_queue 主循环里调用)。"""
        try:
            while True:
                aid, payload = self._audio_state_queue.get_nowait()
                self._on_audio_state(aid, payload)
        except queue.Empty:
            pass

    def _build_debug_page(self, parent):
        def mkbtn(parent, text, cmd, width=6):
            b = tk.Button(parent, text=text, command=cmd, width=width,
                          bg=BTN_BG, fg=BTN_FG, activebackground=BTN_ACTIVE,
                          activeforeground=BTN_FG, relief=tk.FLAT, bd=0,
                          highlightthickness=0, cursor="hand2")
            self._hover_button(b, BTN_BG, BTN_ACTIVE)
            return b

        def mklabel(parent, text):
            return tk.Label(parent, text=text, bg=PANEL_BG, fg=MUTED_FG, font=F_LABEL)

        top = tk.Frame(parent, bg=PANEL_BG, padx=SP_2, pady=SP_2,
                       highlightthickness=1, highlightbackground=ENTRY_BORDER)
        top.pack(fill=tk.X, padx=SP_3, pady=(SP_3, SP_1))

        mklabel(top, "端口:").pack(side=tk.LEFT)
        self.port_cb = ttk.Combobox(top, width=12, state="readonly", style="Dark.TCombobox")
        self.port_cb.pack(side=tk.LEFT, padx=(SP_1, SP_1))
        mkbtn(top, "刷新", lambda: self._refresh_ports(select_esp32=True), width=5).pack(side=tk.LEFT)

        mklabel(top, "波特率:").pack(side=tk.LEFT, padx=(SP_2, 0))
        self.baud_cb = ttk.Combobox(top, width=9, style="Dark.TCombobox", values=[
            "115200", "74880", "230400", "460800", "921600"])
        self.baud_cb.set(str(DEFAULT_BAUD))
        self.baud_cb.pack(side=tk.LEFT, padx=(SP_1, SP_2))

        self.connect_btn = mkbtn(top, "连接", self._toggle_connect)
        self.connect_btn.pack(side=tk.LEFT)

        tk.Checkbutton(top, text="连接时复位", variable=self.reset_on_connect_var,
                       fg=FG_COLOR, bg=PANEL_BG, activebackground=PANEL_BG,
                       activeforeground=FG_COLOR, selectcolor=BTN_BG,
                       highlightthickness=0, bd=0).pack(side=tk.LEFT, padx=(SP_2, 0))

        # 编译/烧录 按钮 (靠右; 烧录会先自动断开串口, 烧完自动重连看开机 log)
        def mktoolbtn(text, kind, width):
            b = tk.Button(top, text=text, width=width, command=lambda: self._run_tool(kind),
                          bg=TOOL_BG, fg="white", activebackground=TOOL_ACTIVE,
                          activeforeground="white", relief=tk.FLAT, bd=0,
                          highlightthickness=0, cursor="hand2", font=F_TOOL)
            self._hover_button(b, TOOL_BG, TOOL_ACTIVE)
            return b
        self.bf_btn = mktoolbtn("编译+烧录", "buildflash", 9)
        self.bf_btn.pack(side=tk.RIGHT, padx=SP_1)
        self.flash_btn = mktoolbtn("烧录", "flash", 6)
        self.flash_btn.pack(side=tk.RIGHT, padx=SP_1)
        self.build_btn = mktoolbtn("编译", "build", 6)
        self.build_btn.pack(side=tk.RIGHT, padx=SP_1)

        project_bar = tk.Frame(parent, bg=PANEL_BG, padx=SP_2, pady=SP_1)
        project_bar.pack(fill=tk.X, padx=SP_3, pady=(0, SP_1))
        mklabel(project_bar, "工程目录:").pack(side=tk.LEFT)
        self.project_root_entry = tk.Entry(
            project_bar, textvariable=self.project_root_var,
            bg=ENTRY_BG, fg=FG_COLOR, insertbackground=FG_COLOR,
            relief=tk.FLAT, highlightthickness=1,
            highlightbackground=ENTRY_BORDER, highlightcolor=ENTRY_BORDER_FOCUS)
        self.project_root_entry.pack(side=tk.LEFT, fill=tk.X, expand=True, padx=SP_1, ipady=1)
        mkbtn(project_bar, "选择目录", self._choose_project_root, width=8).pack(side=tk.LEFT)
        mklabel(project_bar, "留空使用默认目录").pack(side=tk.LEFT, padx=(SP_2, 0))

        # 当前日志文件 (名称可选中复制 / 一键复制完整路径)
        loginfo = tk.Frame(parent, bg=PANEL_BG, padx=SP_2, pady=SP_1)
        loginfo.pack(fill=tk.X, padx=SP_3, pady=(0, SP_1))
        mklabel(loginfo, "日志文件:").pack(side=tk.LEFT)
        self.logfile_var = tk.StringVar(value="未在记录日志 (连接串口后自动生成)")
        self.logfile_entry = tk.Entry(loginfo, textvariable=self.logfile_var, state="readonly",
                                      readonlybackground=ENTRY_BG, fg=FG_COLOR,
                                      relief=tk.FLAT, highlightthickness=1,
                                      highlightbackground=ENTRY_BORDER,
                                      highlightcolor=ENTRY_BORDER_FOCUS)
        self.logfile_entry.pack(side=tk.LEFT, fill=tk.X, expand=True, padx=SP_1, ipady=1)
        mkbtn(loginfo, "复制", self._copy_log_path, width=5).pack(side=tk.LEFT)

        # 等级过滤复选框
        lv_frame = tk.Frame(parent, bg=PANEL_BG, padx=SP_2, pady=SP_1,
                            highlightthickness=1, highlightbackground=ENTRY_BORDER)
        lv_frame.pack(fill=tk.X, padx=SP_3, pady=SP_1)
        mklabel(lv_frame, "显示等级:").pack(side=tk.LEFT)
        for lv in LEVELS:
            cb = tk.Checkbutton(lv_frame, text=LEVEL_LABEL[lv], variable=self.level_vars[lv],
                                command=self._rerender,
                                fg=LEVEL_COLOR[lv], bg=PANEL_BG,
                                activebackground=PANEL_BG, activeforeground=LEVEL_COLOR[lv],
                                selectcolor=BTN_BG, highlightthickness=0, bd=0, padx=SP_1)
            cb.pack(side=tk.LEFT, padx=1)

        mklabel(lv_frame, "  搜索:").pack(side=tk.LEFT, padx=(SP_2, 0))
        se = tk.Entry(lv_frame, textvariable=self.search_var, width=22,
                      bg=ENTRY_BG, fg=FG_COLOR, insertbackground=FG_COLOR,
                      relief=tk.FLAT, highlightthickness=1, highlightbackground=ENTRY_BORDER,
                      highlightcolor=ENTRY_BORDER_FOCUS)
        se.pack(side=tk.LEFT, padx=SP_1, ipady=1)
        se.bind("<KeyRelease>", self._on_search_change)
        se.bind("<Return>", lambda e: self._search_nav(1))
        mkbtn(lv_frame, "▲上", lambda: self._search_nav(-1), width=4).pack(side=tk.LEFT, padx=(SP_1, 0))
        mkbtn(lv_frame, "▼下", lambda: self._search_nav(1), width=4).pack(side=tk.LEFT, padx=(0, SP_1))
        self.match_lbl = mklabel(lv_frame, "0/0")
        self.match_lbl.pack(side=tk.LEFT)
        tk.Checkbutton(lv_frame, text="仅匹配", variable=self.only_match_var,
                       command=self._toggle_only_match,
                       fg=FG_COLOR, bg=PANEL_BG, activebackground=PANEL_BG,
                       activeforeground=FG_COLOR, selectcolor=BTN_BG,
                       highlightthickness=0, bd=0).pack(side=tk.LEFT, padx=(SP_1, 0))

        tk.Checkbutton(lv_frame, text="自动滚动", variable=self.autoscroll_var,
                       command=self._toggle_autoscroll,
                       fg=FG_COLOR, bg=PANEL_BG, activebackground=PANEL_BG,
                       activeforeground=FG_COLOR, selectcolor=BTN_BG,
                       highlightthickness=0, bd=0).pack(side=tk.LEFT, padx=(SP_2, 0))
        self.pause_btn = mkbtn(lv_frame, "暂停", self._toggle_pause)
        self.pause_btn.pack(side=tk.LEFT, padx=SP_1)
        mkbtn(lv_frame, "清屏", self._clear_view).pack(side=tk.LEFT)
        mkbtn(lv_frame, "打开日志", self._open_log_file, width=8).pack(side=tk.LEFT, padx=(SP_2, 0))

        # 左右分栏: 左=log, 右=发送面板 (拖动中间分隔条调整占比)
        paned = tk.PanedWindow(parent, orient=tk.HORIZONTAL, bg=BG_COLOR,
                               sashwidth=6, sashrelief=tk.FLAT, bd=0,
                               sashpad=4)
        paned.pack(fill=tk.BOTH, expand=True, padx=SP_3, pady=(SP_1, SP_3))

        log_frame = tk.Frame(paned, bg=PANEL_BG, highlightthickness=1,
                             highlightbackground=ENTRY_BORDER, highlightcolor=ENTRY_BORDER_FOCUS)
        log_header = tk.Frame(log_frame, bg=PANEL_BG)
        log_header.grid(row=0, column=0, columnspan=2, sticky="ew", padx=SP_2, pady=(6, 0))
        tk.Label(log_header, text=" 日志输出 ", bg=PANEL_BG, fg=TAB_ACCENT,
                 font=F_LOG_B, anchor="w").pack(side=tk.LEFT)
        self._send_panel_btn = mkbtn(log_header, "显示发送面板", self._toggle_send_panel, width=12)
        self._send_panel_btn.pack(side=tk.RIGHT)
        # 虚拟日志列表: 只渲染视口可见行, 百万行不卡
        self.logview = VirtualLogView(log_frame, level_colors=LEVEL_COLOR,
                                      mon_color=MON_COLOR, bg=BG_COLOR, fg=FG_COLOR,
                                      select_bg=SEL_BG, hl_bg=SEARCH_BG, font=F_LOG)
        vsb = ttk.Scrollbar(log_frame, orient=tk.VERTICAL,
                            style="Log.Vertical.TScrollbar")
        self.logview.attach_scrollbar(vsb)
        self.logview.grid(row=1, column=0, sticky="nsew", padx=(SP_2, 0),
                          pady=(6, SP_2))
        vsb.grid(row=1, column=1, sticky="ns", pady=(6, SP_2))
        log_frame.rowconfigure(1, weight=1)
        log_frame.columnconfigure(0, weight=1)
        # 分栏: 日志 700 / 发送面板 630 (默认 1360 窗口下正好铺满; 日志最小 360、发送面板最小 540,
        # 配合窗口 minsize, 保证数据列/编辑框在窗口缩小时仍有可用宽度)
        paned.add(log_frame, minsize=360, stretch="always", width=700)

        send_frame = tk.Frame(paned, bg=PANEL_BG, highlightthickness=1,
                              highlightbackground=ENTRY_BORDER, highlightcolor=ENTRY_BORDER_FOCUS)
        self._build_send_panel(send_frame)
        # 默认只显示日志；需要发送命令时可从日志标题栏展开右侧面板。
        self._debug_paned = paned
        self._send_frame = send_frame
        self._send_panel_visible = False

    def _toggle_send_panel(self):
        """展开或收起监视页右侧发送面板。"""
        self._set_send_panel_visible(not self._send_panel_visible)

    def _can_share_with_sidebar(self):
        """两面板至少 914px，加 24px 外边距、196px sidebar 与 34px rail。"""
        return self.app.winfo_width() >= 1168

    def _set_send_panel_visible(self, visible):
        """幂等切换发送面板；循环发送时保留唯一的停止入口。"""
        visible = bool(visible)
        if visible == self._send_panel_visible:
            return True
        if not visible and self.loop_flag.is_set():
            self._emit_monitor("!! 循环发送中，请先停止循环")
            return False
        if visible and getattr(self.app, "_sidebar_visible", False) and not self._can_share_with_sidebar():
            self.app._set_sidebar_visible(False)
        if visible:
            self._debug_paned.add(self._send_frame, minsize=540,
                                  stretch="always", width=630)
            self._send_panel_btn.config(text="隐藏发送面板")
        else:
            self._debug_paned.forget(self._send_frame)
            self._send_panel_btn.config(text="显示发送面板")
        self._send_panel_visible = visible
        return True

    def _hover_button(self, btn, base, hover):
        """给 tk.Button 绑悬停动效。主题切换后会更新 _hover_base/_hover_active。"""
        btn._hover_base = base
        btn._hover_active = hover
        def enter(_e):
            try:
                if str(btn["state"]) != "disabled":
                    btn.config(bg=btn._hover_active)
            except Exception:
                pass
        def leave(_e):
            try:
                btn.config(bg=btn._hover_base)
            except Exception:
                pass
        btn.bind("<Enter>", enter)
        btn.bind("<Leave>", leave)
        return btn

    def snapshot_palette(self):
        """返回当前大写全局颜色名 -> 值的快照 (主题切换前记录, 供 _theme_walk 映射)。"""
        return {k: globals()[k] for k in (
            "BG_COLOR", "PANEL_BG", "CARD_BG", "FG_COLOR", "MUTED_FG", "BTN_BG",
            "BTN_FG", "ENTRY_BG", "ENTRY_BORDER", "ENTRY_BORDER_FOCUS", "SEL_BG",
            "TAB_BAR_BG", "TAB_BG", "TAB_FG", "TAB_ACCENT", "STATUS_BG", "STATUS_FG",
            "SEND_BG", "TOOL_BG", "LOOP_BG", "LEVEL_COLOR")}

    def apply_theme(self, old=None):
        """主题切换后刷新本页所有自绘控件 (main.py 调用, old=切换前的 palette 快照)。"""
        _load_palette()
        self._init_dark_style()
        self._theme_walk(self, old)
        self.configure(bg=theme.get("bg"))
        if hasattr(self, "_tab_bar"):
            self._tab_bar.config(bg=TAB_BAR_BG)
        for cell in getattr(self, "_tab_cells", []):
            try:
                cell.config(bg=TAB_BAR_BG)
            except Exception:
                pass
        if hasattr(self, "_tab_sep"):
            self._tab_sep.config(bg=ENTRY_BORDER)
        if hasattr(self, "views"):
            self.views.config(bg=BG_COLOR)
        for page in ("page_debug", "page_factory", "page_audio", "page_mcu", "page_upgrade"):
            if hasattr(self, page):
                getattr(self, page).config(bg=BG_COLOR if page != "page_debug" else PANEL_BG)
        self._apply_text_theme()
        self._show_view(getattr(self, "_current_view", "debug"))
        # 升级页工具导航选中态会被 _theme_walk 重置, 主题切换后重画一遍
        if hasattr(self, "_upgrade_pages"):
            self._show_upgrade_tool(getattr(self, "_current_upgrade", "us673"))
        self._last_conn = self._last_rx = self._last_log = self._last_pause = None
        self._update_status()

    def _paint_tree(self, root, bg, fg):
        try:
            root.config(bg=bg)
        except Exception:
            pass
        for w in root.winfo_children():
            try:
                if w.winfo_class() in ("Frame", "Label"):
                    w.config(bg=bg)
                if w.winfo_class() == "Label":
                    w.config(fg=fg)
            except Exception:
                pass
            self._paint_tree(w, bg, fg)

    def _theme_walk(self, root, old_colors=None):
        old_colors = old_colors or {}
        replacements = {
            old_colors.get("BG_COLOR"): BG_COLOR,
            old_colors.get("PANEL_BG"): PANEL_BG,
            old_colors.get("CARD_BG"): CARD_BG,
            old_colors.get("FG_COLOR"): FG_COLOR,
            old_colors.get("MUTED_FG"): MUTED_FG,
            old_colors.get("BTN_BG"): BTN_BG,
            old_colors.get("BTN_FG"): BTN_FG,
            old_colors.get("ENTRY_BG"): ENTRY_BG,
            old_colors.get("ENTRY_BORDER"): ENTRY_BORDER,
            old_colors.get("ENTRY_BORDER_FOCUS"): ENTRY_BORDER_FOCUS,
            old_colors.get("SEL_BG"): SEL_BG,
            old_colors.get("TAB_BAR_BG"): TAB_BAR_BG,
            old_colors.get("TAB_BG"): TAB_BG,
            old_colors.get("TAB_FG"): TAB_FG,
            old_colors.get("TAB_ACCENT"): TAB_ACCENT,
            old_colors.get("STATUS_BG"): STATUS_BG,
            old_colors.get("STATUS_FG"): STATUS_FG,
            old_colors.get("SEND_BG"): SEND_BG,
            old_colors.get("TOOL_BG"): TOOL_BG,
            old_colors.get("LOOP_BG"): LOOP_BG,
        }
        # 日志等级色: 旧主题值 -> 新主题值。已创建的控件 (等级复选框/状态/按钮) 的字色
        # 是创建时写死的, 必须映射替换, 否则切浅色主题后深色主题的亮字会看不清。
        old_levels = old_colors.get("LEVEL_COLOR", {})
        for lv in LEVELS:
            if lv in old_levels and old_levels[lv] != LEVEL_COLOR.get(lv):
                replacements[old_levels[lv]] = LEVEL_COLOR[lv]
        replacements.pop(None, None)
        for w in root.winfo_children():
            cls = w.winfo_class()
            try:
                for opt in ("background", "foreground", "activebackground", "activeforeground",
                            "selectcolor", "highlightbackground", "highlightcolor"):
                    try:
                        current = str(w.cget(opt)).lower()
                    except tk.TclError:
                        continue
                    new = replacements.get(current)
                    if new:
                        w.config(**{opt: new})
                if cls == "Button":
                    self._theme_button(w)
                elif cls == "Entry":
                    w.config(bg=ENTRY_BG, fg=FG_COLOR, insertbackground=FG_COLOR,
                             highlightbackground=ENTRY_BORDER, highlightcolor=ENTRY_BORDER_FOCUS)
                elif cls == "Text":
                    w.config(bg=BG_COLOR, fg=FG_COLOR, insertbackground=FG_COLOR,
                             selectbackground=SEL_BG, selectforeground=FG_COLOR)
            except Exception:
                pass
            self._theme_walk(w, old_colors)


    def _theme_button(self, b):
        text = str(b.cget("text"))
        if text in ("发 送", "发送本行", "启动产测", "打开串口", "✓ 正常"):
            base, hover, fg = SEND_BG, SEND_ACTIVE, HEADER_FG
        elif text in ("编译", "烧录", "编译+烧录", "开始升级"):
            base, hover, fg = TOOL_BG, TOOL_ACTIVE, STATUS_FG
        elif text in ("循环发送", "停止循环", "恢复出厂设置"):
            base, hover, fg = LOOP_BG, LOOP_ACTIVE, STATUS_FG
        elif "异常" in text or "删除" in text:
            base, hover, fg = BTN_BG, BTN_ACTIVE, LEVEL_COLOR["E"]
        else:
            base, hover, fg = BTN_BG, BTN_ACTIVE, BTN_FG
        try:
            b.config(bg=base, fg=fg, activebackground=hover, activeforeground=fg)
            b._hover_base = base
            b._hover_active = hover
        except Exception:
            pass

    def _apply_text_theme(self):
        if hasattr(self, "logview"):
            self.logview.set_colors(level_colors=LEVEL_COLOR, mon_color=MON_COLOR,
                                    bg=BG_COLOR, fg=FG_COLOR, select_bg=SEL_BG,
                                    hl_bg=SEARCH_BG)
        if hasattr(self, "_xlog"):
            self._xlog.config(bg=BG_COLOR, fg=FG_COLOR, insertbackground=FG_COLOR,
                              selectbackground=SEL_BG, selectforeground=FG_COLOR)
            self._xlog.tag_config("ok", foreground=LEVEL_COLOR["I"])
            self._xlog.tag_config("warn", foreground=LEVEL_COLOR["W"])
            self._xlog.tag_config("err", foreground=LEVEL_COLOR["E"])
            self._xlog.tag_config("mon", foreground=MON_COLOR)
        if hasattr(self, "_ft_log"):
            self._ft_log.config(bg=BG_COLOR, fg=FG_COLOR, insertbackground=FG_COLOR,
                                selectbackground=SEL_BG, selectforeground=FG_COLOR)

    def _init_dark_style(self):
        """深色 ttk 样式 (仅下拉框还是 ttk 控件)。"""
        style = ttk.Style()
        try:
            style.theme_use("clam")
        except tk.TclError:
            pass
        style.configure("Dark.TCombobox", fieldbackground=ENTRY_BG, background=BTN_BG,
                        foreground=FG_COLOR, arrowcolor=FG_COLOR, bordercolor=ENTRY_BORDER,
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
        # 进度条 (深色槽 + 青绿填充, 与发送按钮主操作色一致)
        style.configure("LOTA.Horizontal.TProgressbar", troughcolor=ENTRY_BG,
                        background=SEND_BG, bordercolor=ENTRY_BORDER,
                        lightcolor=SEND_BG, darkcolor=SEND_BG)
        # 音量滑动条 (深色槽 + 主题青滑块)
        style.configure("Vol.Horizontal.TScale", troughcolor=ENTRY_BG,
                        background=SEND_BG, bordercolor=ENTRY_BORDER,
                        lightcolor=SEND_BG, darkcolor=SEND_BG,
                        arrowcolor=FG_COLOR, sliderlength=18)
        style.map("Vol.Horizontal.TScale",
                  background=[("active", SEND_ACTIVE), ("!disabled", SEND_BG)])
        # 命令表 Treeview 深色样式 (单控件替代逐行控件, 大幅降低切窗恢复重绘)
        style.configure("Dark.Treeview", background=BG_COLOR, fieldbackground=BG_COLOR,
                        foreground=FG_COLOR, rowheight=24, bordercolor=ENTRY_BORDER)
        style.configure("Dark.Treeview.Heading", background=PANEL_BG, foreground=FG_COLOR,
                        relief="flat", font=F_TREE_H)
        style.map("Dark.Treeview",
                  background=[("selected", SEL_BG), ("!selected", BG_COLOR)],
                  foreground=[("selected", FG_COLOR)])
        style.map("Dark.Treeview.Heading", background=[("active", BTN_ACTIVE)])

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
            self.app.set_status("!! 未选择端口")
            self._last_conn = "!! 未选择端口"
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
        if self._factory_running:
            self._factory_cancel.set()   # 断开时主动中止产测, 否则要耗完各步超时才经 finally 退出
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
        self._close_logfile()   # 释放日志文件句柄, 断开后旧 .log 可被删除
        self._update_status()

    def _open_logfile(self):
        self._close_logfile()   # 先关掉上一份, 释放文件句柄 (否则旧 .log 在 Windows 下删不掉)
        logs_dir = os.path.join(app_dir(), "logs")
        os.makedirs(logs_dir, exist_ok=True)
        ts = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
        self.log_path = os.path.join(logs_dir, f"serial-{ts}.log")
        # 固定 logger 名, 避免每次连接都往 logging 注册表里泄漏一个带打开句柄的 logger 对象
        lg = logging.getLogger("serial-monitor")
        lg.setLevel(logging.INFO)
        lg.handlers.clear()
        h = logging.handlers.RotatingFileHandler(
            self.log_path, maxBytes=LOG_MAX_BYTES, backupCount=LOG_BACKUP, encoding="utf-8")
        h.setFormatter(logging.Formatter("%(message)s"))
        lg.addHandler(h)
        lg.propagate = False
        self.file_logger = lg
        self.file_handler = h
        if hasattr(self, "logfile_var"):
            self.logfile_var.set(self.log_path)

    def _close_logfile(self):
        """关闭当前日志文件 handler, 释放 Windows 文件句柄。"""
        if self.file_handler is not None:
            try:
                self.file_handler.close()
            except Exception:
                pass
            if self.file_logger is not None:
                try:
                    self.file_logger.removeHandler(self.file_handler)
                except Exception:
                    pass
            self.file_handler = None
        self.file_logger = None
        if hasattr(self, "logfile_var"):
            self.logfile_var.set("未在记录日志 (连接串口后自动生成)")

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
                # 取"当前可用字节", 不要 read(4096) 死等读满/超时: pyserial 的 read(N) 会阻塞到读满 N 或
                # timeout(0.2s), 小帧永远读不满 4096 → 每次都白等满 0.2s。用 in_waiting 立即取走已到字节,
                # 空闲时才 read(1) 短阻塞等第一个字节 (US673 透传逐帧 ack 定速时低延迟要紧)。
                n = self.ser.in_waiting
                data = self.ser.read(n if n else 1)
            except Exception:
                # 掉线: 关口, 置空, 下轮重连。透传期若因 ESP32 重启掉线, 顺势切回文本模式(见 _pt_finish)。
                try:
                    self.ser.close()
                except Exception:
                    pass
                self.ser = None
                self._passthru_active = False
                self._passthru_buf.clear()
                self.q.put(("EVT", "disconnected"))
                continue
            if not data:
                continue
            # US673 透传升级期: 进来的是裸 CIAS 帧(二进制), 不按行处理, 喂给帧解析器抽 OTA 响应给 worker。
            if self._passthru_active:
                self._pt_feed_cias(data)
                continue
            # 3) 解复用同一条 USB 流: 文本 log 行(\n 分隔) + 二进制 AT 回包帧
            #    (41 54 00 01 | aid | len | payload | cksum)。AT 回包不带换行, 若只按
            #    \n 拆行会卡在行缓冲里显示不出来(表现为"发命令没回应"), 故按帧签名+校验
            #    和把回包抽出来单独显示成 DEV-RX> 行。
            buf += data
            while True:
                fi, ftotal, complete = self._find_at_frame(buf)
                if fi < 0:
                    buf = self._flush_text_lines(buf)
                    break
                # 帧前的文本按 \n 吐出整行, 但残行(被帧腰斩的半行)不 force 吐出——留住
                # 等帧后字节拼回。否则一条长 log 行被穿插的 AT 回包帧腰斩时, 帧之后到达的
                # 尾部字节会断成独立一行(如 "...lrg=4718592" 被断出孤零零的 "92")。
                residual = self._flush_text_lines(buf[:fi])
                if not complete:
                    buf = residual + buf[fi:]          # 残行 + 帧头(未收全), 留到下轮
                    break
                self._emit_at_frame(buf[fi:fi + ftotal])
                buf = residual + buf[fi + ftotal:]     # 抠掉帧, 残行与帧后文本重组回同一行

    @staticmethod
    def _find_at_frame(buf):
        """在混合流里定位第一个 AT 回包帧(41 54 00 01 | aid2 | len2 | payload | cksum)。
        返回 (index, total_len, complete):
          index < 0        -> 没有可信帧;
          complete=False   -> 帧头可信但整帧未收全, 调用方应留住等后续字节。
        用版本(00 01)+ payload 长度上限 + 校验和三重判定, 避免把文本里的 'AT' 误判成帧。
        性能: 用 bytes.find 一次跳到候选帧头, 取代逐字节 Python 循环——混合流里文本字节
        远多于帧, 逐字节扫是高吞吐时的热点; find 走 C 层 Boyer-Moore, 命中前零 Python 开销。"""
        AT_SIG = b"\x41\x54\x00\x01"
        n = len(buf)
        i = buf.find(AT_SIG)
        while i >= 0 and i + 8 <= n:
            plen = (buf[i + 6] << 8) | buf[i + 7]
            if plen <= 512:
                total = 9 + plen
                if i + total <= n:
                    if (sum(buf[i:i + total - 1]) & 0xFF) == buf[i + total - 1]:
                        return i, total, True
                    # 校验和不符 -> 非帧, 从下一字节继续找候选帧头
                else:
                    return i, total, False   # 帧头可信、字节不够, 等下一轮
            i = buf.find(AT_SIG, i + 1)
        return -1, 0, False

    def _flush_text_lines(self, chunk, force=False):
        """把 chunk 里以 \\n 分隔的整行落盘+入队; 默认保留末尾残行留待续拼,
        force=True(其后紧跟一帧)时把残行也作为一整行吐出并返回空。
        性能: 一次 split 切出所有整行, 取代循环里逐行 split(b'\\n',1)+b'\\n' in 的
        双重扫描——大块文本(几百行/批)时省掉每行一次子串查找。"""
        if not chunk:
            return chunk
        parts = chunk.split(b"\n")
        # 末段是无 \n 结尾的残行: force 时作为整行吐出并清空, 否则保留等续拼
        last = parts.pop()
        for raw in parts:
            self._emit_text_line(raw)
        if force and last:
            self._emit_text_line(last)
            return b""
        return last

    def _emit_text_line(self, raw):
        line = raw.decode("utf-8", errors="replace").rstrip("\r")
        line = _ANSI_RE.sub("", line)
        ts = _now_hms_ms()
        if self.file_logger:
            self.file_logger.info(f"[{ts}] {line}")
        self.q.put(("LINE", ts, line))

    def _emit_at_frame(self, frame):
        """解析、显示并分发一整帧AT回包。

        参数：
            self：当前串口页面实例，用于访问回包规格和各消费队列。
            frame：已通过校验的完整AT回包字节。
        返回：
            无返回值。
        """
        aid = (frame[4] << 8) | frame[5]
        plen = (frame[6] << 8) | frame[7]
        payload = frame[8:8 + plen]
        self._record_controller.on_at_response(aid, payload)
        spec = getattr(self, "at_rsp_spec", {}).get(aid)
        name = spec[0] if spec else None
        kind = spec[1] if spec else "auto"
        detail = fmt_at_payload(payload, kind)
        head = f"0x{aid:04X}" + (f" {name}" if name else "")
        msg = f"DEV-RX> {frame.hex(' ').upper()}  | {head} len={plen}"
        if plen:
            msg += f" = {detail}"
        self.q.put(("MONMSG", msg))
        # 产测运行时: 额外把结构化 (aid, payload) 投递给产测 worker 消费 (显示逻辑不变)
        if self._factory_running:
            self._factory_resp_queue.put((aid, bytes(payload)))
        # 音频页状态: 音量/gain 回包投递给主线程更新右侧状态区 (无需进入产测模式)
        if aid in (0x8401, 0x8204, 0x841E):
            self._audio_state_queue.put((aid, bytes(payload)))

    # ---------------------------------------------------------------- 主线程消费
    def _xmodem_tick(self):
        """XModem 接收页实时进度: 主线程每帧轮询 worker 的计数器刷新状态栏/进度条。

        worker 每收一块只更新普通 int 变量 (GIL 下读写原子), 不再逐块投递 UI 消息;
        否则大固件上千块 = 上千条队列消息, 主线程逐条改控件必然卡。
        按帧率合并刷新后, 传输再快 UI 更新频率也封顶在刷新帧率。"""
        if not self._xmodem_running:
            return
        pkts = self._xmodem_pkts
        tot = self._xmodem_total_pkts
        if tot > 0:
            pct = min(100, pkts * 100 // tot)
            txt = f"接收中 {pkts}/{tot} 包 ({pct}%) / {self._xmodem_bytes} 字节"
        else:
            pct = 0
            txt = f"接收中 {pkts} 包 / {self._xmodem_bytes} 字节"
        if txt != self._xstat_last:
            self._xstat_last = txt
            self._xstat_lbl.config(text=txt)
            if tot > 0:
                self._xbar["value"] = pct

    def _drain_queue(self):
        """按刷新节拍消费主事件队列和音频子队列。

        参数：
            self：当前串口页面实例，用于读取队列并更新界面。
        返回：
            无返回值。
        """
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
                elif kind == "MONMSG":       # 线程安全的工具提示(供发送线程用)
                    self._emit_monitor(item[1])
                elif kind == "LOOPSTOP":     # 循环发送结束, 主线程复位按钮
                    self._emit_monitor("=== 循环发送已停止 ===")
                    self._sync_loop_controls()
                elif kind == "TOOLDONE":     # 编译/烧录子进程结束, 主线程收尾
                    self._on_tool_done()
                elif kind == "LOTA":         # US673 烧录: worker 线程更新进度/状态/收尾
                    self._on_lota_ui(item[1])
                elif kind == "FACTORY":      # 产测: worker 线程更新步骤/状态/日志/收尾
                    self._on_factory_ui(item[1])
                elif kind == "XMSG":        # MCU XModem 接收: worker 线程更新日志/状态/收尾
                    self._on_xmodem_ui(item[1])
                elif kind == "AUDIOSTATE":  # 音频页: reader 投递的音量/gain 回包
                    self._on_audio_state(item[1], item[2])
                elif kind == "LOADLOG":     # 打开日志文件: 批量追加到虚拟列表
                    batch = item[1]
                    if self.paused:
                        self._paused_buffer.extend(batch)
                    else:
                        self.logview.append_many(batch)
                    self.rx_count += len(batch)
                n += 1
        except queue.Empty:
            pass

        self._drain_audio_state_queue()   # 音频页状态回包 -> 更新右侧状态区
        self._drain_record_ui_queue()     # 录音 worker/WS/HTTP -> Tk 主线程

        # 已连接但长时间无输出 -> 提示等待
        if self.connected and not self.idle_notified:
            if time.monotonic() - self.last_activity > IDLE_SEC:
                self._emit_monitor("… 等待日志打印 (设备已连接, 暂无输出)")
                self.idle_notified = True

        self._update_status()
        self._xmodem_tick()   # XModem 接收页进度: 轮询刷新, 不走消息队列 (大固件不卡)
        # 调度下一帧: 有数据活跃高频, 空闲降频省 CPU
        if n > 0:
            interval = REFRESH_MS
        else:
            interval = IDLE_REFRESH_MS
        self.after(interval, self._drain_queue)

    def _on_line(self, ts, line):
        level = parse_level(line)
        self.rx_count += 1
        self.last_activity = time.monotonic()
        self.idle_notified = False
        if self.paused:
            self._paused_buffer.append((level, line))
        else:
            self.logview.append(level, line)

    def _on_event(self, evt):
        if evt == "connected":
            self.connected = True
            self.last_activity = time.monotonic()
            self.idle_notified = False
            self._emit_monitor(f"=== 已连接 {self.port} @ {self.baud} ===")
        elif evt == "disconnected":
            # 串口掉线表示 ESP32 已离线，同时清理录音连接和右侧状态。
            self.connected = False
            self._record_controller.handle_device_disconnect()
            self._emit_monitor("=== 工具已断开连接 (设备掉线/拔出), 正在等待重连… ===")
        elif evt == "waiting_port":
            self.connected = False
            self._emit_monitor(f"… 等待设备 {self.port} 上线 (插入/上电即自动连接)")

    def _emit_monitor(self, msg):
        """工具自身提示: 落盘 + 始终显示 (不受等级/搜索过滤)。"""
        ts = _now_hms_ms()
        if self.file_logger:
            self.file_logger.info(f"[{ts}] >>> {msg}")
        if self.paused:
            self._paused_buffer.append(("MON", msg))
        else:
            self.logview.append("MON", msg)

    # ---------------------------------------------------------------- 视图过滤
    def _apply_view_filter(self):
        """把等级复选框 + 仅匹配开关同步到虚拟列表 (等级/搜索过滤变化共用入口)。"""
        allowed = {lv for lv in LEVELS if self.level_vars[lv].get()}
        term = self.search_var.get().strip()
        self.logview.set_filter(allowed, term,
                                filter_mode=self.only_match_var.get())
        self._update_match_label()

    def _update_match_label(self):
        cnt = self.logview.match_count
        pos = self.logview.match_pos
        self.match_lbl.config(text=f"{pos}/{cnt}")

    def _rerender(self):
        """过滤条件变化时重建视图 (等级复选框/仅匹配/搜索 共用)。"""
        self._apply_view_filter()

    # ---------------------------------------------------------------- 搜索
    def _on_search_change(self, _evt=None):
        """搜索输入防抖: 键入停顿后才应用, 避免逐键重渲染卡顿。"""
        if self._search_after is not None:
            self.after_cancel(self._search_after)
        self._search_after = self.after(SEARCH_DEBOUNCE_MS, self._do_search_apply)

    def _do_search_apply(self):
        self._search_after = None
        self._apply_view_filter()

    def _toggle_only_match(self):
        self._apply_view_filter()

    def _search_nav(self, direction):
        """跳到上/下一个搜索匹配。"""
        res = self.logview.search_next(direction)
        if res is None:
            self.match_lbl.config(text="0/0")
            return
        cur, cnt = res
        self.autoscroll_var.set(False)   # 停止自动滚动, 否则新日志会把视图拽走
        self.logview.set_autoscroll(False)
        self.match_lbl.config(text=f"{cur + 1}/{cnt}")

    # ---------------------------------------------------------------- 按钮
    def _toggle_autoscroll(self):
        self.logview.set_autoscroll(self.autoscroll_var.get())

    def _toggle_pause(self):
        self.paused = not self.paused
        self.pause_btn.config(text="继续" if self.paused else "暂停")
        if not self.paused:
            if self._paused_buffer:      # 恢复: 补入暂停期间攒下的行
                self.logview.append_many(self._paused_buffer)
                self._paused_buffer = []
        self._update_status()

    def _clear_view(self):
        self.logview.clear()
        self._paused_buffer.clear()
        self._update_match_label()

    # ---------------------------------------------------------------- 打开日志
    def _open_log_file(self):
        """打开一个或多个 .log 文件, 解析每行追加到日志视图 (离线回放/性能压测)。
        支持反复加载同一文件凑百万行。"""
        paths = filedialog.askopenfilenames(
            title="选择日志文件 (可多选, 可重复加载)",
            filetypes=[("日志", "*.log"), ("文本", "*.txt"), ("所有文件", "*.*")])
        if not paths:
            return
        threading.Thread(target=self._load_log_files, args=(paths,), daemon=True).start()

    def _load_log_files(self, paths):
        for path in paths:
            try:
                with open(path, "r", encoding="utf-8", errors="replace") as f:
                    lines = f.read().splitlines()
            except Exception as e:
                self._emit_monitor(f"!! 打开日志失败 {path}: {e}")
                continue
            batch = [(parse_level(ln.rstrip("\r")), ln.rstrip("\r")) for ln in lines]
            self.q.put(("LOADLOG", batch))
            self._emit_monitor(f"▤ 已读取 {os.path.basename(path)} ({len(batch)} 行)")

    def _copy_log_path(self):
        """把当前正在记录的 .log 文件完整路径复制到剪贴板。"""
        path = self.log_path
        if not path:
            self.app.set_status("!! 当前未在记录日志")
            return
        self.clipboard_clear()
        self.clipboard_append(path)
        self.app.set_status(f"已复制日志路径: {path}")

    def _update_status(self):
        """状态栏限频 (~2Hz) 去重后交给主窗口全局状态栏。"""
        now = time.monotonic()
        if now - self._last_status_t < STATUS_INTERVAL_S:
            return
        self._last_status_t = now
        if not self.active:
            conn_txt = "未连接"
        elif self.connected:
            conn_txt = f"● 已连接 {self.port}@{self.baud}"
        else:
            conn_txt = f"◐ 等待 {self.port} 重连…"
        rx_txt = f"↓ {self.rx_count} 行 · 显示 {self.logview.visible_count}"
        log_txt = ""
        if self.log_path:
            if now - self._status_size_t > 1.0:
                self._status_size = os.path.getsize(self.log_path) if os.path.exists(self.log_path) else 0
                self._status_size_t = now
            log_txt = f"▤ {os.path.basename(self.log_path)} ({self._status_size/1024:.0f}KB)"
        pause_txt = "⏸ 已暂停" if self.paused else ""
        full = "   ".join(x for x in (conn_txt, rx_txt, log_txt, pause_txt) if x)
        if full != self._last_conn:
            self._last_conn = full
            self.app.set_status(full)

    def _on_configure(self, e):
        """记录窗口缩放，并在变窄后优先保留发送/停止区域。"""
        if e.widget is self:
            self._last_resize = time.monotonic()
            if (self._send_panel_visible and
                    getattr(self.app, "_sidebar_visible", False) and
                    not self._can_share_with_sidebar()):
                self.app._set_sidebar_visible(False)

    def shutdown(self):
        """停止页面全部后台任务并释放串口与录音资源。

        参数：
            self：当前串口页面实例，用于关闭其持有的全部运行资源。
        返回：
            无返回值。
        """
        self.loop_flag.clear()
        self._record_controller.shutdown()
        self._xmodem_cancel.set()        # 先让 XModem worker 退出, 避免关串口时它还在读
        if self._xser:
            try:
                self._xser.close()
            except Exception:
                pass
            self._xser = None
        self._stop()

    # ================================================================ 编译/烧录
    def _choose_project_root(self):
        current = self.project_root_var.get().strip() or PROJECT_ROOT
        path = filedialog.askdirectory(title="选择 ESP-IDF 工程目录", initialdir=current)
        if path:
            self.project_root_var.set(os.path.normpath(path))

    def _get_project_root(self):
        path = self.project_root_var.get().strip()
        return os.path.abspath(os.path.expanduser(path)) if path else PROJECT_ROOT

    def _run_tool(self, kind):
        """启动 编译/烧录/编译+烧录 子进程 (后台线程, 输出流式进日志)。
        烧录类任务需要串口, 而监视器正占着口 -> 先自动断开, 烧完再自动重连。"""
        if self._tool_running:
            self._emit_monitor("!! 已有编译/烧录任务在运行, 请稍候")
            return
        if self._lota_running:
            self._emit_monitor("!! US673 串口烧录进行中, 请稍候")
            return
        if self._factory_running:
            self._emit_monitor("!! 产测进行中, 请稍候")
            return
        project_root = self._get_project_root()
        if not os.path.isfile(os.path.join(project_root, "CMakeLists.txt")):
            self._emit_monitor(f"!! 不是 ESP-IDF 工程目录: {project_root}")
            messagebox.showwarning("工程目录", "所选目录中没有 CMakeLists.txt，请重新选择工程根目录。")
            return
        need_port = kind in ("flash", "buildflash")
        port = self.port_cb.get().strip() or (detect_esp32_port() or "")
        if need_port and not port:
            self._emit_monitor("!! 未选择/检测到端口, 无法烧录")
            return

        self._tool_running = True
        self._set_tool_buttons(False)
        self._tool_reconnect = False
        if need_port and self.active:
            self._emit_monitor("=== 烧录前断开串口, 释放端口给 esptool ===")
            self._stop()
            self._tool_reconnect = True
            self.connect_btn.config(state=tk.DISABLED)

        cmd = self._tool_cmd(kind, port)
        threading.Thread(target=self._tool_worker, args=(kind, cmd, project_root), daemon=True).start()

    def _tool_cmd(self, kind, port):
        prof = f". '{IDF_PROFILE}'; "
        if kind == "build":
            return prof + "idf.py build"
        if kind == "flash":
            return prof + f"idf.py -p {port} flash"
        return prof + f"idf.py -p {port} build flash"   # buildflash: 显式先编译再烧

    def _tool_worker(self, kind, cmd, project_root):
        label = TOOL_LABEL[kind]
        self.q.put(("MONMSG", f"=== 开始{label}  (cwd={project_root}) ==="))
        try:
            flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
            proc = subprocess.Popen(
                ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-Command", cmd],
                cwd=project_root, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                text=True, encoding="utf-8", errors="replace", bufsize=1, creationflags=flags)
            for line in proc.stdout:
                self.q.put(("MONMSG", line.rstrip("\r\n")))
            proc.wait()
            rc = proc.returncode
            self.q.put(("MONMSG", f"=== {label}{'成功' if rc == 0 else '失败'} (退出码 {rc}) ==="))
        except Exception as e:
            self.q.put(("MONMSG", f"!! {label} 启动失败: {e}"))
        self.q.put(("TOOLDONE", None))

    def _on_tool_done(self):
        self._tool_running = False
        self._set_tool_buttons(True)
        self.connect_btn.config(state=tk.NORMAL)
        if self._tool_reconnect:
            self._tool_reconnect = False
            self._emit_monitor("=== 烧录结束, 重新连接串口 ===")
            self._start()

    def _set_tool_buttons(self, enabled):
        st = tk.NORMAL if enabled else tk.DISABLED
        for name in ("build_btn", "flash_btn", "bf_btn"):
            b = getattr(self, name, None)
            if b is not None:
                try:
                    b.config(state=st)
                except Exception:
                    pass

    # ================================================================ 发送面板
    def _cmd_file(self):
        return os.path.join(app_dir(), "commands.json")

    def _seed_default_commands(self, path):
        """首次运行(exe 旁无 commands.json)时, 用打包进 exe 的初始版本创建一份。
        这样只需分发单个 exe: 运行后自动在 exe 旁生成可编辑的 commands.json。"""
        src = resource_path("commands.json")
        try:
            if os.path.abspath(src) == os.path.abspath(path):
                return   # 源码模式下二者同一文件, 无需 seed
            if os.path.exists(src):
                shutil.copyfile(src, path)
        except Exception:
            pass

    def _load_commands(self):
        path = self._cmd_file()
        if not os.path.exists(path):
            self._seed_default_commands(path)
        try:
            with open(path, encoding="utf-8") as f:
                self.commands = json.load(f)
        except Exception:
            self.commands = []
        for c in self.commands:
            c.setdefault("label", "")
            c.setdefault("hex", True)
            c.setdefault("data", "")
            c.setdefault("delay_ms", 1000)
            c.setdefault("loop", True)
        self._build_rsp_spec()

    def _build_rsp_spec(self):
        """从命令表构建AT响应命令字到名称和解码类型的映射。

        参数：
            self：当前串口页面实例，用于读取命令表并保存响应规格。
        返回：
            无返回值。
        """
        spec = {}
        for c in self.commands:
            fmt = c.get("fmt")
            if not fmt:
                continue
            req = _req_aid_of(c.get("data", ""), c.get("hex", True))
            if req is not None:
                spec[req | 0x8000] = (c.get("response_label", c.get("label", "")), fmt)
        self.at_rsp_spec = spec

    def _save_commands(self):
        self._apply_edit()
        try:
            with open(self._cmd_file(), "w", encoding="utf-8") as f:
                json.dump(self.commands, f, ensure_ascii=False, indent=2)
            self._build_rsp_spec()
            self._emit_monitor(f"命令已保存 ({len(self.commands)} 条) -> commands.json")
        except Exception as e:
            self._emit_monitor(f"!! 保存命令失败: {e}")

    # --- 发送 (可被主线程或循环线程调用; 日志经队列回主线程, 保证线程安全) ---
    def _log_tx(self, msg):
        self.q.put(("MONMSG", msg))

    def _parse_tx(self, data_str, is_hex, append_crlf=False):
        if is_hex:
            hexs = re.sub(r"[\s,]+", "", data_str)
            if len(hexs) == 0:
                raise ValueError("空数据")
            if len(hexs) % 2 != 0:
                raise ValueError("HEX 位数为奇数")
            return bytes.fromhex(hexs)
        b = data_str.encode("utf-8")
        if append_crlf:
            b += b"\r\n"
        return b

    def _tx(self, data_str, is_hex, append_crlf=False):
        if self._lota_running:
            self._log_tx("!! US673 串口烧录进行中, 暂停其它发送")
            return False
        if self._factory_running:
            self._log_tx("!! 产测进行中, 暂停其它发送")
            return False
        if not (self.ser and self.connected):
            self._log_tx("!! 未连接, 无法发送")
            return False
        try:
            payload = self._parse_tx(data_str, is_hex, append_crlf)
        except Exception as e:
            self._log_tx(f"!! 数据解析失败: {e}  [{data_str}]")
            return False
        try:
            self.ser.write(payload)
        except Exception as e:
            self._log_tx(f"!! 发送失败: {e}")
            return False
        self._log_tx("PC-TX> " + (payload.hex(" ").upper() if is_hex else data_str))
        return True

    def _build_send_panel(self, container):
        def mkbtn(parent, text, cmd, width=6):
            b = tk.Button(parent, text=text, command=cmd, width=width,
                          bg=BTN_BG, fg=BTN_FG, activebackground=BTN_ACTIVE,
                          activeforeground=BTN_FG, relief=tk.FLAT, bd=0,
                          highlightthickness=0, cursor="hand2")
            self._hover_button(b, BTN_BG, BTN_ACTIVE)
            return b

        # 自由发送
        free = tk.Frame(container, bg=PANEL_BG, padx=SP_2, pady=SP_2)
        free.pack(fill=tk.X)
        tk.Label(free, text=" 串口发送 ", bg=PANEL_BG, fg=TAB_ACCENT,
                 font=F_LOG_B).pack(side=tk.LEFT, padx=(0, SP_2))
        ent = tk.Entry(free, textvariable=self.free_send_var, bg=ENTRY_BG, fg=FG_COLOR,
                       insertbackground=FG_COLOR, relief=tk.FLAT, highlightthickness=1,
                       highlightbackground=ENTRY_BORDER, highlightcolor=ENTRY_BORDER_FOCUS)
        ent.pack(side=tk.LEFT, fill=tk.X, expand=True, padx=SP_1, ipady=2)
        ent.bind("<Return>", lambda e: self._send_free())
        tk.Checkbutton(free, text="HEX", variable=self.hex_send_var, fg=FG_COLOR, bg=PANEL_BG,
                       activebackground=PANEL_BG, activeforeground=FG_COLOR, selectcolor=BTN_BG,
                       highlightthickness=0, bd=0).pack(side=tk.LEFT, padx=(SP_1, 0))
        tk.Checkbutton(free, text="加\\r\\n", variable=self.crlf_var, fg=FG_COLOR, bg=PANEL_BG,
                       activebackground=PANEL_BG, activeforeground=FG_COLOR, selectcolor=BTN_BG,
                       highlightthickness=0, bd=0).pack(side=tk.LEFT)
        send_btn = tk.Button(free, text="发 送", command=self._send_free, width=8,
                  bg=SEND_BG, fg="white", activebackground=SEND_ACTIVE, activeforeground="white",
                  relief=tk.FLAT, bd=0, highlightthickness=0, cursor="hand2",
                  font=F_BODY_B)
        self._hover_button(send_btn, SEND_BG, SEND_ACTIVE)
        send_btn.pack(side=tk.LEFT, padx=SP_1, ipady=2)

        # 底部控制 + 编辑区先以 side=BOTTOM 锚到底部(从下往上: bottom -> edit),
        # 命令表(Treeview) 最后 expand 吃中间剩余空间。否则 expand 的表格会把底部面板挤出可视区。

        # 底部控制 (side=BOTTOM)
        bottom = tk.Frame(container, bg=PANEL_BG, padx=SP_1, pady=SP_1)
        bottom.pack(fill=tk.X, side=tk.BOTTOM)
        mkbtn(bottom, "＋添加", self._add_cmd_row, width=6).pack(side=tk.LEFT)
        mkbtn(bottom, "保存", self._save_commands, width=6).pack(side=tk.LEFT, padx=SP_1)
        mkbtn(bottom, "导入ini", self._import_ini, width=7).pack(side=tk.LEFT)
        self.loop_btn = tk.Button(bottom, text="循环发送", command=self._toggle_loop, width=10,
                                  bg=LOOP_BG, fg="white", activebackground=LOOP_ACTIVE,
                                  activeforeground="white", relief=tk.FLAT, bd=0,
                                  highlightthickness=0, cursor="hand2", font=F_TOOL)
        self._hover_button(self.loop_btn, LOOP_BG, LOOP_ACTIVE)
        self.loop_btn.pack(side=tk.RIGHT)
        tk.Label(bottom, text="(勾选'循环'列的命令按序反复发)", bg=PANEL_BG,
                 fg=MUTED_FG).pack(side=tk.RIGHT, padx=SP_1)

        # 编辑区 (side=BOTTOM, 在 bottom 之上): 数据列弹性伸缩, 右侧固定列不被挤压
        edit = tk.Frame(container, bg=PANEL_BG, padx=SP_1, pady=SP_1)
        edit.pack(fill=tk.X, side=tk.BOTTOM)
        # 数据/备注列一起弹性伸缩 (数据 2 : 备注 1): 窗口缩小时数据编辑框不会被固定列挤成 ~70px
        edit.grid_columnconfigure(4, weight=2, minsize=100)
        edit.grid_columnconfigure(6, weight=1, minsize=40)
        tk.Label(edit, text="选中行:", bg=PANEL_BG, fg=MUTED_FG).grid(row=0, column=0, sticky="w")
        tk.Checkbutton(edit, text="循环", variable=self.edit_loop_var, command=self._apply_edit,
                       fg=FG_COLOR, bg=PANEL_BG, activebackground=PANEL_BG, activeforeground=FG_COLOR,
                       selectcolor=BTN_BG, highlightthickness=0, bd=0).grid(row=0, column=1)
        tk.Checkbutton(edit, text="HEX", variable=self.edit_hex_var, command=self._apply_edit,
                       fg=FG_COLOR, bg=PANEL_BG, activebackground=PANEL_BG, activeforeground=FG_COLOR,
                       selectcolor=BTN_BG, highlightthickness=0, bd=0).grid(row=0, column=2, padx=(0, 4))
        tk.Label(edit, text="数据", bg=PANEL_BG, fg=MUTED_FG).grid(row=0, column=3)
        dat = tk.Entry(edit, textvariable=self.edit_data_var, bg=ENTRY_BG, fg=FG_COLOR,
                       insertbackground=FG_COLOR, relief=tk.FLAT, highlightthickness=1,
                       highlightbackground=ENTRY_BORDER, highlightcolor=ENTRY_BORDER_FOCUS)
        dat.grid(row=0, column=4, sticky="ew", padx=(2, 6), ipady=1)
        self._edit_bind(dat)
        tk.Label(edit, text="备注", bg=PANEL_BG, fg=MUTED_FG).grid(row=0, column=5)
        le = tk.Entry(edit, textvariable=self.edit_label_var, width=8, bg=ENTRY_BG, fg=FG_COLOR,
                      insertbackground=FG_COLOR, relief=tk.FLAT, highlightthickness=1,
                      highlightbackground=ENTRY_BORDER, highlightcolor=ENTRY_BORDER_FOCUS)
        le.grid(row=0, column=6, padx=2)
        self._edit_bind(le)
        tk.Label(edit, text="延时", bg=PANEL_BG, fg=MUTED_FG).grid(row=0, column=7)
        de = tk.Entry(edit, textvariable=self.edit_delay_var, width=5, bg=ENTRY_BG, fg=FG_COLOR,
                      insertbackground=FG_COLOR, relief=tk.FLAT, highlightthickness=1,
                      highlightbackground=ENTRY_BORDER, highlightcolor=ENTRY_BORDER_FOCUS)
        de.grid(row=0, column=8, padx=2)
        self._edit_bind(de)
        send_row_btn = tk.Button(edit, text="发送本行", width=8, bg=SEND_BG, fg="white", relief=tk.FLAT, bd=0,
                  activebackground=SEND_ACTIVE, activeforeground="white", cursor="hand2",
                  font=F_TOOL, command=self._send_selected)
        self._hover_button(send_row_btn, SEND_BG, SEND_ACTIVE)
        send_row_btn.grid(row=0, column=9, padx=(6, 2))
        del_btn = tk.Button(edit, text="✕删除", width=5, bg=BTN_BG, fg=LEVEL_COLOR["E"], relief=tk.FLAT, bd=0,
                  activebackground=BTN_ACTIVE, activeforeground=LEVEL_COLOR["E"], cursor="hand2",
                  command=self._delete_selected)
        self._hover_button(del_btn, BTN_BG, BTN_ACTIVE)
        del_btn.grid(row=0, column=10)

        # 命令表: 单个 Treeview 替代几百个逐行控件(切窗恢复重绘 ~550ms -> ~60ms)。最后 pack+expand 吃中间。
        mid = tk.Frame(container, bg=BG_COLOR)
        cols = ("loop", "hex", "data", "label", "delay")
        self.tree = ttk.Treeview(mid, columns=cols, show="headings", selectmode="browse",
                                 style="Dark.Treeview")
        self.tree.heading("loop", text="循环")
        self.tree.column("loop", width=44, anchor="center", stretch=False)
        self.tree.heading("hex", text="HEX")
        self.tree.column("hex", width=44, anchor="center", stretch=False)
        self.tree.heading("data", text="数据")
        # minwidth: 数据列缩到 240 即触发横向滚动, 不随面板宽度被压成几十 px
        self.tree.column("data", width=280, minwidth=240, anchor="w")
        self.tree.heading("label", text="备注")
        self.tree.column("label", width=90, anchor="w", stretch=False)
        self.tree.heading("delay", text="延时ms")
        self.tree.column("delay", width=56, anchor="center", stretch=False)
        tvsb = ttk.Scrollbar(mid, orient="vertical", command=self.tree.yview)
        thsb = ttk.Scrollbar(mid, orient="horizontal", command=self.tree.xview)
        self.tree.configure(yscrollcommand=tvsb.set, xscrollcommand=thsb.set)
        self.tree.pack(side=tk.LEFT, fill=tk.BOTH, expand=True)
        tvsb.pack(side=tk.RIGHT, fill=tk.Y)
        thsb.pack(side=tk.BOTTOM, fill=tk.X)
        self.tree.bind("<<TreeviewSelect>>", self._on_tree_select)
        self.tree.bind("<Button-1>", self._on_tree_click)   # 点"循环"/"HEX"列直接勾选(免进编辑区)
        mid.pack(fill=tk.BOTH, expand=True, padx=6, pady=2)

        self._refresh_tree()

    def _build_upgrade_page(self, parent):
        """升级页: 左侧升级工具导航 + 右侧工具详情。后续新增升级只往 _upgrade_tools 追加一项。"""
        parent.configure(bg=BG_COLOR)
        parent.grid_rowconfigure(0, weight=1)
        parent.grid_columnconfigure(0, weight=0, minsize=210)
        parent.grid_columnconfigure(1, weight=1)

        def mkbtn(parent, text, cmd, width=6):
            b = tk.Button(parent, text=text, command=cmd, width=width,
                          bg=BTN_BG, fg=BTN_FG, activebackground=BTN_ACTIVE,
                          activeforeground=BTN_FG, relief=tk.FLAT, bd=0,
                          highlightthickness=0, cursor="hand2")
            self._hover_button(b, BTN_BG, BTN_ACTIVE)
            return b

        # ── 左侧: 升级工具导航 ──
        nav = tk.Frame(parent, bg=PANEL_BG, highlightthickness=1,
                       highlightbackground=ENTRY_BORDER, highlightcolor=ENTRY_BORDER_FOCUS)
        nav.grid(row=0, column=0, sticky="nsw", padx=(SP_3, SP_1), pady=SP_3)
        tk.Label(nav, text="升级工具", bg=PANEL_BG, fg=FG_COLOR,
                 font=("", 13, "bold")).pack(anchor="w", padx=SP_4, pady=(SP_4, SP_2))

        def mknavbtn(text, key):
            b = tk.Button(nav, text=text, command=lambda: self._show_upgrade_tool(key),
                          bg=BTN_BG, fg=BTN_FG, activebackground=BTN_ACTIVE,
                          activeforeground=BTN_FG, relief=tk.FLAT, bd=0,
                          highlightthickness=0, cursor="hand2", anchor="w",
                          padx=SP_3, pady=6, font=F_BODY_B)
            self._hover_button(b, BTN_BG, BTN_ACTIVE)
            return b

        # (key, 名称, 说明) — 后续新升级工具在此追加一项即可
        self._upgrade_tools = [
            ("us673", "US673 固件升级", "经 ESP32 原生USB 透传直连 US673 跑 CIAS OTA"),
        ]
        self._upgrade_btns = {}
        self._upgrade_pages = {}
        for key, label, desc in self._upgrade_tools:
            cell = tk.Frame(nav, bg=PANEL_BG)
            cell.pack(fill=tk.X, padx=SP_2, pady=2)
            b = mknavbtn(label, key)
            b.pack(fill=tk.X)
            tk.Label(cell, text=desc, bg=PANEL_BG, fg=MUTED_FG, font=F_LABEL,
                     anchor="w", justify="left", wraplength=170).pack(
                fill=tk.X, padx=(SP_3, 0), pady=(0, 4))
            self._upgrade_btns[key] = b

        # ── 右侧: 工具详情区 ──
        content = tk.Frame(parent, bg=BG_COLOR)
        content.grid(row=0, column=1, sticky="nsew", padx=(SP_1, SP_3), pady=SP_3)
        for key, label, _desc in self._upgrade_tools:
            page = tk.Frame(content, bg=PANEL_BG, highlightthickness=1,
                            highlightbackground=ENTRY_BORDER,
                            highlightcolor=ENTRY_BORDER_FOCUS)
            self._upgrade_pages[key] = page
        self._build_lota_panel(self._upgrade_pages["us673"], mkbtn)
        self._show_upgrade_tool("us673")

    def _show_upgrade_tool(self, key):
        """升级页: 切换左侧工具 -> 右侧详情 (pack/forget, 隐藏页不参与重绘)。"""
        if key not in self._upgrade_pages:
            return
        self._current_upgrade = key
        for k, p in self._upgrade_pages.items():
            if k == key:
                p.pack(fill=tk.BOTH, expand=True)
            else:
                p.pack_forget()
        for k, b in self._upgrade_btns.items():
            active = (k == key)
            b.config(bg=SEL_BG if active else BTN_BG,
                     fg=FG_COLOR if active else BTN_FG,
                     activebackground=TAB_ACTIVE_BG if active else BTN_ACTIVE,
                     activeforeground=FG_COLOR if active else BTN_FG)
            b._hover_base = SEL_BG if active else BTN_BG
            b._hover_active = TAB_ACTIVE_BG if active else BTN_ACTIVE

    def _build_lota_panel(self, container, mkbtn):
        """US673 串口透传升级面板 (升级页右侧详情区): 固件选择 + 进度 + 状态。"""
        lota = tk.Frame(container, bg=PANEL_BG, padx=SP_4, pady=SP_4)
        lota.pack(fill=tk.BOTH, expand=True)

        # 标题行
        head = tk.Frame(lota, bg=PANEL_BG)
        head.pack(fill=tk.X)
        tk.Label(head, text="US673 固件升级", bg=PANEL_BG, fg=FG_COLOR,
                 font=("", 15, "bold")).pack(side=tk.LEFT, pady=6)
        tk.Label(head, text="选 *_ota.bin, 经 ESP32 原生USB 透传直连 US673 烧录 (CIAS OTA)",
                 bg=PANEL_BG, fg=MUTED_FG, font=F_BODY).pack(side=tk.LEFT, padx=(SP_4, 0), pady=6)
        tk.Label(head, text="需先在『调试』页连接 ESP32", bg=PANEL_BG, fg=LEVEL_COLOR["W"],
                 font=F_LABEL).pack(side=tk.RIGHT, pady=6)

        sep = tk.Frame(lota, bg=ENTRY_BORDER, height=1)
        sep.pack(fill=tk.X, pady=(4, SP_2))

        # 固件选择行 (按钮先 side=RIGHT 锚右占位, 文件名 Label 最后 side=LEFT+expand 填中间,
        # 长名自动裁切; 否则长文件名把 Label 请求宽度撑大, 按钮会被挤出右边看不见)
        frow = tk.Frame(lota, bg=PANEL_BG)
        frow.pack(fill=tk.X, pady=(SP_2, 0))
        mkbtn(frow, "选择固件", self._lota_choose_file, width=10).pack(side=tk.LEFT)
        self._lota_cancel_btn = mkbtn(frow, "取消", self._lota_on_cancel, width=6)
        self._lota_cancel_btn.config(state=tk.DISABLED)
        self._lota_cancel_btn.pack(side=tk.RIGHT)
        self._lota_start_btn = tk.Button(
            frow, text="开始升级", command=self._lota_start, width=10,
            bg=TOOL_BG, fg="white", activebackground=TOOL_ACTIVE, activeforeground="white",
            relief=tk.FLAT, bd=0, highlightthickness=0, cursor="hand2", font=F_TOOL)
        self._hover_button(self._lota_start_btn, TOOL_BG, TOOL_ACTIVE)
        self._lota_start_btn.pack(side=tk.RIGHT, padx=SP_2)
        self._lota_file_lbl = tk.Label(frow, text="(未选择 *_ota.bin)", bg=PANEL_BG,
                                       fg=MUTED_FG, anchor="w", font=F_BODY)
        self._lota_file_lbl.pack(side=tk.LEFT, fill=tk.X, expand=True, padx=SP_3)

        # 进度
        b1 = tk.Frame(lota, bg=PANEL_BG)
        b1.pack(fill=tk.X, pady=(SP_4, 0))
        tk.Label(b1, text="PC→US673", bg=PANEL_BG, fg=MUTED_FG, width=11,
                 anchor="w", font=F_BODY).pack(side=tk.LEFT)
        self._lota_bar = ttk.Progressbar(b1, style="LOTA.Horizontal.TProgressbar",
                                         maximum=100, length=280)
        self._lota_bar.pack(side=tk.LEFT, fill=tk.X, expand=True)

        self._lota_status = tk.Label(lota, text="就绪", bg=PANEL_BG, fg=MUTED_FG,
                                     anchor="w", font=F_BODY)
        self._lota_status.pack(fill=tk.X, pady=(SP_3, 0))

    # ---- US673 串口透传升级: 帧构造 / 线程安全 UI / worker ----
    def _lota_frame(self, aid, payload=b""):
        """AT/spec 帧: 41 54 00 01 <aid BE> <len BE> <payload> <cksum>。仅用于发"进入透传"命令。
        cksum = 除校验字节外所有字节求和 & 0xFF (与 ESP32 calculate_checksum 一致)。"""
        n = len(payload)
        body = bytes([0x41, 0x54, 0x00, 0x01,
                      (aid >> 8) & 0xFF, aid & 0xFF,
                      (n >> 8) & 0xFF, n & 0xFF]) + payload
        return body + bytes([sum(body) & 0xFF])

    def _cias_frame(self, cmd, payload=b""):
        """CIAS 帧(桥接后直连 US673): magic + checksum(仅数据) + cmd + len + version + fill + data。"""
        cs = (sum(payload) & 0xFFFF) if payload else 0
        return struct.pack("<IHHHHI", CIAS_MAGIC, cs, cmd, len(payload),
                           CIAS_VERSION, CIAS_DEF_FILL) + payload

    def _pt_feed_cias(self, data):
        """reader 线程: 累积裸字节, 按 CIAS magic 抽帧, OTA 响应帧投递给 worker。"""
        buf = self._passthru_buf
        buf.extend(data)
        magic = struct.pack("<I", CIAS_MAGIC)
        while True:
            idx = buf.find(magic)
            if idx < 0:
                if len(buf) > 3:      # 留末尾3字节, 防 magic 跨读被切断
                    del buf[:-3]
                return
            if idx > 0:
                del buf[:idx]         # 丢弃 magic 前的杂字节(可能是静音前漏出的日志尾)
            if len(buf) < CIAS_HDR_SZ:
                return
            _, _, cmd, dl, _, _ = struct.unpack("<IHHHHI", bytes(buf[:CIAS_HDR_SZ]))
            if dl > 2048:             # 合法载荷 ≤1024; 过大 = 假 magic, 跳1字节重找, 防卡死
                del buf[:1]
                continue
            fl = CIAS_HDR_SZ + dl
            if len(buf) < fl:
                return
            payload = bytes(buf[CIAS_HDR_SZ:fl])
            del buf[:fl]
            if cmd in (CIAS_OTA_START, CIAS_OTA_DATA_OK, CIAS_OTA_SUCESS,
                       CIAS_OTA_FAIL, CIAS_OTA_CHECKSUM_ERR, CIAS_OTA_DATA_FINISH):
                self._ota_resp_queue.put((cmd, payload))

    def _lota_ui(self, item):
        """worker 线程 -> 主线程: 更新进度条/状态/收尾 (勿在工作线程碰 tk 控件)。"""
        self.q.put(("LOTA", item))

    def _on_lota_ui(self, item):
        key, val = item
        if key == "bar":
            self._lota_bar["value"] = val
        elif key == "status":
            self._lota_status.config(text=val)
            self._emit_monitor(f">> US673: {val}")
        elif key == "done":
            self._lota_running = False
            self._lota_start_btn.config(state=tk.NORMAL)
            self._lota_cancel_btn.config(state=tk.DISABLED)
            self._set_tool_buttons(True)
            self.connect_btn.config(state=tk.NORMAL)
            self._emit_monitor("=== US673 串口透传升级结束 (%s) ===" % ("成功" if val else "失败/中止"))

    def _lota_choose_file(self):
        path = filedialog.askopenfilename(
            title="选择 US673 固件 (*_ota.bin)",
            filetypes=[("US673 OTA bin", "*_ota.bin"), ("bin", "*.bin"), ("all", "*.*")])
        if path:
            self._lota_file = path
            self._lota_file_lbl.config(text=os.path.basename(path), fg=FG_COLOR)

    def _lota_start(self):
        if self._lota_running:
            return
        if self._tool_running:
            self._lota_ui(("status", "!! 有编译/烧录任务在运行, 请稍候"))
            return
        if self._factory_running:
            self._lota_ui(("status", "!! 产测进行中, 请稍候"))
            return
        if not (self.ser and self.connected):
            self._lota_ui(("status", "!! 未连接, 无法升级 US673"))
            return
        if not self._lota_file or not os.path.exists(self._lota_file):
            self._lota_ui(("status", "!! 请先选择 US673 固件 (*_ota.bin)"))
            return
        self._lota_running = True
        self._lota_cancel.clear()
        self._lota_start_btn.config(state=tk.DISABLED)
        self._lota_cancel_btn.config(state=tk.NORMAL)
        self._set_tool_buttons(False)
        self.connect_btn.config(state=tk.DISABLED)
        self._lota_bar["value"] = 0
        threading.Thread(target=self._lota_worker, args=(self._lota_file,), daemon=True).start()

    def _lota_on_cancel(self):
        if self._lota_running:
            self._lota_cancel.set()
            self._emit_monitor("=== 请求取消 US673 升级 ===")

    def _pt_send_cias(self, cmd, payload=b""):
        try:
            self.ser.write(self._cias_frame(cmd, payload))
        except Exception as e:
            self._lota_ui(("status", f"!! 发送失败: {e}"))

    def _pt_wait_resp(self, timeout):
        """等 reader 解析出的 OTA 响应帧 (cmd, data); 超时/取消返回 None。"""
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if self._lota_cancel.is_set():
                return None
            try:
                return self._ota_resp_queue.get(timeout=0.1)
            except queue.Empty:
                continue
        return None

    def _pt_finish(self, ok, msg):
        """收尾: 发退出魔术字令 ESP32 重启退出桥接。ESP32-S3 的 USB-JTAG 软重启后端口常**不掉线**,
        没有掉线事件来切回文本模式, 故这里等几秒(仍 discard 吞掉 US673/ESP32 重启过渡期裸字节)后
        主动切回文本模式, 让重启后的 ESP32 日志能正常显示。端口若真掉线, reader 掉线分支也会切回。"""
        try:
            if self.ser and self.connected:
                self.ser.write(PT_EXIT_MAGIC)
        except Exception:
            pass
        self._lota_ui(("status", msg))
        if self._passthru_active:
            time.sleep(3.0)                 # 等 ESP32 重启; 期间裸字节继续被 discard, 不显示成乱码
            self._passthru_active = False
            self._passthru_buf.clear()
        self._lota_ui(("done", ok))

    def _lota_worker(self, path):
        try:
            with open(path, "rb") as f:
                fw = f.read()
        except Exception as e:
            self._pt_finish(False, f"读文件失败: {e}")
            return
        size = len(fw)
        if size == 0:
            self._pt_finish(False, "固件为空")
            return
        if size > PT_MAX_SIZE:
            self._pt_finish(False, f"固件 {size}B 超上限 {PT_MAX_SIZE}B")
            return

        # 1) 发 AT 进入命令 → reader 切 CIAS 帧模式。ESP32 收到即静音日志+裸转发, 给它一点时间切换。
        self._lota_ui(("status", "进入 US673 透传桥接…"))
        try:
            self.ser.write(self._lota_frame(PT_ENTER_AID, b""))
        except Exception as e:
            self._pt_finish(False, f"进入桥接失败: {e}")
            return
        while not self._ota_resp_queue.empty():
            self._ota_resp_queue.get_nowait()
        self._passthru_buf.clear()   # 清上次中止残留(此刻 active 仍 False, reader 不会并发碰它)
        self._passthru_active = True
        time.sleep(0.3)

        try:
            # 2) OTA_START + size(4B小端)。桥接切换有竞态, START 多试几次。
            self._lota_ui(("status", f"OTA_START size={size}"))
            started = False
            for _ in range(3):
                if self._lota_cancel.is_set():
                    self._pt_finish(False, "已取消")
                    return
                self._pt_send_cias(CIAS_OTA_START, struct.pack("<I", size))
                r = self._pt_wait_resp(PT_RESP_TIMEOUT)
                if r and r[0] == CIAS_OTA_START:
                    started = True
                    break
            if not started:
                self._pt_finish(False, "OTA_START 无响应 (桥接/US673 未就绪)")
                return
            self._lota_ui(("status", "US673 确认 OTA_START, 传输中…"))

            # 3) OTA_DATA: seq(4B小端)+data(≤1020), 逐帧 ack
            total = (size + PT_PKT_SIZE - 1) // PT_PKT_SIZE
            seq = 0
            while seq < total:
                if self._lota_cancel.is_set():
                    self._pt_finish(False, "已取消")
                    return
                chunk = fw[seq * PT_PKT_SIZE: seq * PT_PKT_SIZE + PT_PKT_SIZE]
                payload = struct.pack("<I", seq) + chunk
                ok = False
                for _ in range(PT_MAX_RETRY):
                    if self._lota_cancel.is_set():
                        self._pt_finish(False, "已取消")
                        return
                    self._pt_send_cias(CIAS_OTA_DATA, payload)
                    r = self._pt_wait_resp(PT_RESP_TIMEOUT)
                    if r is None:
                        continue                       # 超时重试
                    if r[0] == CIAS_OTA_DATA_OK:
                        if len(r[1]) >= 4:
                            ack = struct.unpack("<I", r[1][:4])[0]
                            if ack != seq:
                                seq = ack               # 按设备确认的 seq 对齐
                        ok = True
                        break
                    if r[0] == CIAS_OTA_CHECKSUM_ERR:
                        continue                       # 校验错重试
                    if r[0] == CIAS_OTA_FAIL:
                        self._pt_finish(False, "US673 报告 FAIL")
                        return
                if not ok:
                    self._pt_finish(False, f"seq={seq} 重试 {PT_MAX_RETRY} 次失败")
                    return
                seq += 1
                self._lota_ui(("bar", int(min(seq * PT_PKT_SIZE, size) * 100 / size)))

            # 4) DATA_FINISH → 等 SUCESS
            self._lota_ui(("status", "发送 DATA_FINISH, 等待 US673 校验…"))
            self._pt_send_cias(CIAS_OTA_DATA_FINISH, b"")
            r = self._pt_wait_resp(PT_FINISH_TIMEOUT)
            if r and r[0] == CIAS_OTA_SUCESS:
                self._lota_ui(("bar", 100))
                self._pt_finish(True, "US673 升级成功! 设备将重启")
            else:
                self._pt_finish(False, f"升级失败/超时 (resp={hex(r[0]) if r else None})")
        except Exception as e:
            self._pt_finish(False, f"透传异常: {e}")

    def _edit_bind(self, entry):
        """编辑区 Entry: 失焦/回车即把改动写回 self.commands + 刷新对应表格行。"""
        entry.bind("<FocusOut>", lambda e: self._apply_edit())
        entry.bind("<Return>", lambda e: self._apply_edit())

    def _row_values(self, c):
        return ("✓" if c.get("loop") else "", "✓" if c.get("hex") else "",
                c.get("data", ""), c.get("label", ""), c.get("delay_ms", 1000))

    def _refresh_tree(self):
        """按 self.commands 全量重建 Treeview 行(iid = 索引字符串)。增/删/导入后调用。"""
        self.tree.delete(*self.tree.get_children())
        for i, c in enumerate(self.commands):
            self.tree.insert("", "end", iid=str(i), values=self._row_values(c))

    def _edit_load(self, idx):
        """把 commands[idx] 载入编辑区。"""
        c = self.commands[idx]
        self.edit_loop_var.set(bool(c.get("loop")))
        self.edit_hex_var.set(bool(c.get("hex", True)))
        self.edit_data_var.set(c.get("data", ""))
        self.edit_label_var.set(c.get("label", ""))
        self.edit_delay_var.set(str(c.get("delay_ms", 1000)))
        self._editing_iid = str(idx)

    def _clear_edit(self):
        self._editing_iid = None
        self.edit_data_var.set("")
        self.edit_label_var.set("")
        self.edit_delay_var.set("1000")
        self.edit_loop_var.set(False)
        self.edit_hex_var.set(True)

    def _apply_edit(self):
        """把编辑区当前值写回 commands[编辑行] 并刷新该行显示。发送/保存/循环/切行前调用。"""
        iid = self._editing_iid
        if iid is None:
            return
        idx = int(iid)
        if idx >= len(self.commands):
            self._editing_iid = None
            return
        try:
            delay = int(self.edit_delay_var.get())
        except ValueError:
            delay = 1000
        self.commands[idx] = {
            "label": self.edit_label_var.get(),
            "hex": bool(self.edit_hex_var.get()),
            "data": self.edit_data_var.get().strip(),
            "delay_ms": delay,
            "loop": bool(self.edit_loop_var.get()),
        }
        if self.tree.exists(iid):
            self.tree.item(iid, values=self._row_values(self.commands[idx]))

    def _on_tree_select(self, _evt=None):
        sel = self.tree.selection()
        if sel:
            self._edit_load(int(sel[0]))

    def _on_tree_click(self, e):
        """点"循环"(#1)/"HEX"(#2)列直接切换该行布尔值, 免去进编辑区; 其它列走正常选中。"""
        if self.tree.identify_region(e.x, e.y) != "cell":
            return
        col = self.tree.identify_column(e.x)
        row = self.tree.identify_row(e.y)
        if not row or col not in ("#1", "#2"):
            return
        idx = int(row)
        key = "loop" if col == "#1" else "hex"
        self.commands[idx][key] = not self.commands[idx].get(key, False)
        self.tree.item(row, values=self._row_values(self.commands[idx]))
        if self._editing_iid == row:   # 该行正在编辑区 -> 同步复选框
            (self.edit_loop_var if key == "loop" else self.edit_hex_var).set(self.commands[idx][key])

    def _add_cmd_row(self):
        self._apply_edit()
        self.commands.append({"label": "", "hex": True, "data": "", "delay_ms": 1000, "loop": False})
        self._refresh_tree()
        iid = str(len(self.commands) - 1)
        self.tree.selection_set(iid)
        self.tree.see(iid)
        self._edit_load(int(iid))

    def _delete_selected(self):
        sel = self.tree.selection()
        if not sel:
            self._emit_monitor("!! 未选中要删除的命令行")
            return
        del self.commands[int(sel[0])]
        self._clear_edit()
        self._refresh_tree()

    def _send_free(self):
        """发送自由输入区的AT数据，并在录音控制期间阻止响应串扰。

        参数：
            self：当前串口页面实例，用于检查录音状态并发送输入数据。
        返回：
            无返回值。
        """
        # 已建立录音连接或后台录音动作正在执行时，手动AT都可能抢占同命令字响应。
        if self._record_controller.connected or self._record_busy:
            self._emit_monitor("!! 录音控制进行中，无法手动发送 AT")
            return
        self._tx(self.free_send_var.get(), self.hex_send_var.get(), self.crlf_var.get())

    def _send_selected(self):
        """发送命令表当前选中行，并在录音控制期间阻止响应串扰。

        参数：
            self：当前串口页面实例，用于检查录音状态和读取选中命令。
        返回：
            无返回值。
        """
        # 已建立录音连接或后台录音动作正在执行时，命令表发送都可能抢占同命令字响应。
        if self._record_controller.connected or self._record_busy:
            self._emit_monitor("!! 录音控制进行中，无法手动发送 AT")
            return
        self._apply_edit()
        sel = self.tree.selection()
        if not sel:
            self._emit_monitor("!! 未选中要发送的命令行")
            return
        c = self.commands[int(sel[0])]
        self._tx(c.get("data", ""), bool(c.get("hex", True)))

    def _sync_loop_controls(self):
        running = self.loop_flag.is_set()
        if hasattr(self, "loop_btn"):
            self.loop_btn.config(text="停止循环" if running else "循环发送")
        if running:
            if not self._loop_global_btn.winfo_manager():
                self._loop_global_btn.pack(side=tk.RIGHT, padx=SP_2, pady=2)
        else:
            self._loop_global_btn.pack_forget()

    def _toggle_loop(self):
        """启动或停止命令表循环发送，并避开产测与录音控制。

        参数：
            self：当前串口页面实例，用于检查互斥状态并控制循环线程。
        返回：
            无返回值。
        """
        if self._factory_running:
            self._emit_monitor("!! 产测进行中, 无法启动循环发送")
            return
        if self.loop_flag.is_set():
            self.loop_flag.clear()
            self._sync_loop_controls()
        else:
            # 已建立录音连接时循环命令会抢占响应；后台录音动作执行时串口也必须保持独占。
            if self._record_controller.connected or self._record_busy:
                self._emit_monitor("!! 录音控制进行中，无法启动循环发送")
                return
            self._apply_edit()
            if not (self.ser and self.connected):
                self._emit_monitor("!! 未连接, 无法循环发送")
                return
            self.loop_flag.set()
            self._sync_loop_controls()
            self._loop_thread = threading.Thread(target=self._loop_worker, daemon=True)
            self._loop_thread.start()

    def _loop_worker(self):
        while self.loop_flag.is_set():
            sent_any = False
            for c in self.commands:
                if not self.loop_flag.is_set():
                    break
                if not c.get("loop", False) or not c.get("data", "").strip():
                    continue
                sent_any = True
                self._tx(c["data"], c.get("hex", True))
                end = time.monotonic() + max(0, c.get("delay_ms", 1000)) / 1000.0
                while time.monotonic() < end and self.loop_flag.is_set():
                    time.sleep(0.02)
            if not sent_any:      # 没有勾选任何循环项, 避免空转
                self._log_tx("!! 无勾选'循环'的命令, 已停止")
                self.loop_flag.clear()
                break
        # 通知主线程复位按钮(勿在工作线程碰tk控件)
        self.q.put(("LOOPSTOP", None))

    def _import_ini(self):
        path = filedialog.askopenfilename(
            title="选择 sscom ini", filetypes=[("ini", "*.ini"), ("all", "*.*")])
        if not path:
            return
        try:
            raw = open(path, "rb").read()
            txt = raw.decode("gbk", "replace")
            meta, data = {}, {}
            for line in txt.splitlines():
                m = re.match(r"^N(\d+)=(.*)$", line.strip())
                if not m:
                    continue
                n = int(m.group(1)); rest = m.group(2)
                if n > 100:
                    p = rest.split(",", 2)
                    if len(p) >= 3:
                        meta[n - 100] = (p[1].strip(), p[2].strip())
                else:
                    p = rest.split(",", 1)
                    if len(p) >= 2:
                        data[n] = (p[0].strip().upper() == "H", p[1].strip())
            n_new = 0
            for idx in sorted(set(meta) & set(data)):
                label, delay = meta[idx]
                is_hex, payload = data[idx]
                if not payload.strip():
                    continue
                self.commands.append({"label": label, "hex": is_hex, "data": payload,
                                      "delay_ms": int(delay) if delay.isdigit() else 1000, "loop": True})
                n_new += 1
            if n_new:
                self._refresh_tree()
            self._emit_monitor(f"从 ini 导入 {n_new} 条命令 (记得点'保存')")
        except Exception as e:
            self._emit_monitor(f"!! 导入 ini 失败: {e}")

    # ================================================================ 产测
    # ---- 产测配置文件读写 (factory_config.json, 独立于 commands.json) ----
    def _factory_cfg_file(self):
        return os.path.join(app_dir(), "factory_config.json")

    def _load_factory_cfg(self):
        try:
            with open(self._factory_cfg_file(), encoding="utf-8") as f:
                cfg = json.load(f)
            self.ft_ssid_var.set(str(cfg.get("wifi_ssid", "")))
            self.ft_pwd_var.set(str(cfg.get("wifi_password", "")))
        except Exception:
            pass   # 首次运行无配置文件, 忽略

    def _save_factory_cfg(self):
        try:
            with open(self._factory_cfg_file(), "w", encoding="utf-8") as f:
                json.dump({"wifi_ssid": self.ft_ssid_var.get().strip(),
                           "wifi_password": self.ft_pwd_var.get()},
                          f, ensure_ascii=False, indent=2)
        except Exception as e:
            self._emit_monitor(f"!! 保存产测配置失败: {e}")

    # ---- UI ----
    # ================================================================ MCU XModem 升级测试
    # 独立第二路串口 + XMODEM-CRC 接收状态机, 模拟外部 MCU 把 ESP32 发来的固件收下存盘。
    # 协议对端 = components/net/xmodem/xmodem_transmitter.c (XMODEM-CRC: 收方发 C 启动,
    #   每包 SOH|id|~id|128B data|crc_hi|crc_lo (128B 块) 或 STX|id|~id|1024B data|crc_hi|crc_lo
    #   (XMODEM-1K, >1M 固件用), 收方 ACK/NACK, 发方 EOT 结束)。
    def _build_mcu_page(self, parent):
        parent.configure(bg=BG_COLOR)

        # ── 顶部: 独立串口选择 + 打开/关闭 ──
        top = tk.Frame(parent, bg=PANEL_BG, padx=10, pady=8)
        top.pack(fill=tk.X)
        tk.Label(top, text="端口:", bg=PANEL_BG, fg=MUTED_FG).pack(side=tk.LEFT)
        self._xport_cb = ttk.Combobox(top, width=14, state="readonly", style="Dark.TCombobox")
        self._xport_cb.pack(side=tk.LEFT, padx=(2, 4))
        xrefresh_btn = tk.Button(top, text="刷新", command=self._xrefresh_ports, width=5,
                  bg=BTN_BG, fg=BTN_FG, activebackground=BTN_ACTIVE, activeforeground=BTN_FG,
                  relief=tk.FLAT, bd=0, highlightthickness=0, cursor="hand2")
        self._hover_button(xrefresh_btn, BTN_BG, BTN_ACTIVE)
        xrefresh_btn.pack(side=tk.LEFT)
        tk.Label(top, text="波特率:", bg=PANEL_BG, fg=MUTED_FG).pack(side=tk.LEFT, padx=(10, 0))
        self._xbaud_cb = ttk.Combobox(top, width=9, style="Dark.TCombobox",
                                       values=["115200", "230400", "460800", "921600", "1000000"])
        self._xbaud_cb.set("115200")
        self._xbaud_cb.pack(side=tk.LEFT, padx=(2, 8))
        self._xopen_btn = tk.Button(top, text="打开串口", command=self._xtoggle_port, width=9,
                                    bg=SEND_BG, fg="white", activebackground=SEND_ACTIVE,
                                    activeforeground="white", relief=tk.FLAT, bd=0,
                                    highlightthickness=0, cursor="hand2", font=F_TOOL)
        self._hover_button(self._xopen_btn, SEND_BG, SEND_ACTIVE)
        self._xopen_btn.pack(side=tk.LEFT)
        self._xport_state = tk.Label(top, text="未打开", bg=PANEL_BG, fg=MUTED_FG)
        self._xport_state.pack(side=tk.LEFT, padx=(10, 0))

        # ── 控制条: 停止接收 / 打开 logs 目录 ──
        # 打开串口即自动进入接收 (XModem 协议由接收方发 C 主导, 必须自动启动, 否则 ESP32 等不到 C 超时),
        # 故无"开始接收"按钮; "停止"会同时关闭串口。
        ctrl = tk.Frame(parent, bg=PANEL_BG, padx=10, pady=4)
        ctrl.pack(fill=tk.X)
        self._xstop_btn = tk.Button(ctrl, text="停止接收", command=self._xmodem_stop, width=12,
                                    bg=BTN_BG, fg=BTN_FG, activebackground=BTN_ACTIVE,
                                    activeforeground=BTN_FG, relief=tk.FLAT, bd=0,
                                    highlightthickness=0, cursor="hand2", state=tk.DISABLED)
        self._hover_button(self._xstop_btn, BTN_BG, BTN_ACTIVE)
        self._xstop_btn.pack(side=tk.LEFT)
        xlogs_btn = tk.Button(ctrl, text="打开 logs 目录", command=self._xopen_logs_dir, width=14,
                  bg=BTN_BG, fg=BTN_FG, activebackground=BTN_ACTIVE, activeforeground=BTN_FG,
                  relief=tk.FLAT, bd=0, highlightthickness=0, cursor="hand2")
        self._hover_button(xlogs_btn, BTN_BG, BTN_ACTIVE)
        xlogs_btn.pack(side=tk.LEFT, padx=6)

        fault = tk.Frame(parent, bg=PANEL_BG, padx=10, pady=4)
        fault.pack(fill=tk.X)
        tk.Label(fault, text="异常模拟:", bg=PANEL_BG, fg=MUTED_FG).pack(side=tk.LEFT)
        fault_defs = [
            ("CAN 中止", self._xfault_can),
            ("丢 ACK 至超时", self._xfault_drop_ack),
            ("MCU 重启/PID 干扰", self._xfault_pid_reboot),
            ("EOT 首次 NACK", self._xfault_eot_nack),
            ("EOT 不 ACK", self._xfault_eot_no_ack),
            ("下一包 NACK", self._xfault_nack_once),
        ]
        self._xf_buttons = []
        for text, command in fault_defs:
            btn = tk.Button(fault, text=text, command=command, bg=BTN_BG, fg=BTN_FG,
                            activebackground=BTN_ACTIVE, activeforeground=BTN_FG,
                            relief=tk.FLAT, bd=0, highlightthickness=0,
                            cursor="hand2", state=tk.DISABLED)
            self._hover_button(btn, BTN_BG, BTN_ACTIVE)
            btn.pack(side=tk.LEFT, padx=(6, 0))
            self._xf_buttons.append(btn)

        # ── 进度 + 统计 ──
        stat = tk.Frame(parent, bg=PANEL_BG, padx=10, pady=6)
        stat.pack(fill=tk.X)
        self._xbar = ttk.Progressbar(stat, style="LOTA.Horizontal.TProgressbar",
                                     maximum=100, length=420)
        self._xbar.pack(side=tk.LEFT, fill=tk.X, expand=True)
        self._xstat_lbl = tk.Label(stat, text="就绪  (0 包 / 0 字节)", bg=PANEL_BG, fg=FG_COLOR,
                                   anchor=tk.W, font=F_LABEL)
        self._xstat_lbl.pack(side=tk.LEFT, padx=(10, 0))

        # ── 接收日志 (只读 Text + 竖滚动条) ──
        logf = tk.Frame(parent, bg=BG_COLOR)
        logf.pack(fill=tk.BOTH, expand=True, padx=8, pady=(4, 8))
        self._xlog = tk.Text(logf, wrap=tk.WORD, font=("Consolas", 10),
                             bg=BG_COLOR, fg=FG_COLOR, insertbackground=FG_COLOR,
                             relief=tk.FLAT, bd=0, state=tk.DISABLED,
                             padx=6, pady=4, spacing1=1, spacing3=1,
                             selectbackground=SEL_BG, selectforeground=FG_COLOR,
                             highlightthickness=1, highlightbackground=ENTRY_BORDER,
                             highlightcolor=ENTRY_BORDER)
        xsb = ttk.Scrollbar(logf, orient=tk.VERTICAL, command=self._xlog.yview,
                            style="Log.Vertical.TScrollbar")
        self._xlog.configure(yscrollcommand=xsb.set)
        self._xlog.pack(side=tk.LEFT, fill=tk.BOTH, expand=True, padx=(4, 0), pady=2)
        xsb.pack(side=tk.LEFT, fill=tk.Y, pady=2)
        self._xlog.tag_config("ok", foreground=LEVEL_COLOR["I"])
        self._xlog.tag_config("warn", foreground=LEVEL_COLOR["W"])
        self._xlog.tag_config("err", foreground=LEVEL_COLOR["E"])
        self._xlog.tag_config("mon", foreground=MON_COLOR)

        self._xrefresh_ports()

    def _xfault_can(self):
        self._xf_can.set()
        self._xlog_put("已触发：发送双 CAN 并退出", "warn")

    def _xfault_drop_ack(self):
        if self._xf_drop_ack.is_set():
            self._xf_drop_ack.clear()
            self._xf_buttons[1].config(text="丢 ACK 至超时")
            self._xlog_put("已恢复数据 ACK", "mon")
        else:
            self._xf_drop_ack.set()
            self._xf_buttons[1].config(text="恢复 ACK")
            self._xlog_put("已触发：持续丢弃数据 ACK", "warn")

    def _xfault_pid_reboot(self):
        self._xf_pid_reboot.set()
        self._xlog_put("已触发：模拟 MCU 重启并发送 PID 干扰", "warn")

    def _xfault_eot_nack(self):
        self._xf_eot_no_ack.clear()
        self._xf_eot_nack.set()
        self._xf_buttons[4].config(text="EOT 不 ACK")
        self._xlog_put("已触发：下一个 EOT 回复 NACK", "warn")

    def _xfault_eot_no_ack(self):
        if self._xf_eot_no_ack.is_set():
            self._xf_eot_no_ack.clear()
            self._xf_buttons[4].config(text="EOT 不 ACK")
            self._xlog_put("已恢复 EOT ACK", "mon")
        else:
            self._xf_eot_nack.clear()
            self._xf_eot_no_ack.set()
            self._xf_buttons[4].config(text="恢复 EOT ACK")
            self._xlog_put("已触发：持续丢弃 EOT ACK", "warn")

    def _xfault_nack_once(self):
        self._xf_nack_once.set()
        self._xlog_put("已触发：下一包回复 NACK", "warn")

    def _xfault_reset(self):
        for event in (self._xf_can, self._xf_drop_ack, self._xf_pid_reboot,
                      self._xf_eot_nack, self._xf_eot_no_ack, self._xf_nack_once):
            event.clear()
        if self._xf_buttons:
            self._xf_buttons[1].config(text="丢 ACK 至超时")
            self._xf_buttons[4].config(text="EOT 不 ACK")

    # ---- 独立串口 ----
    def _xrefresh_ports(self):
        ports = list_ports()
        self._xport_cb["values"] = ports
        if ports and not self._xport_cb.get():
            self._xport_cb.set(ports[0])

    def _xtoggle_port(self):
        if self._xser and self._xser.is_open:
            self._xclose_port()
        else:
            self._xopen_port()

    def _xopen_port(self):
        port = self._xport_cb.get().strip()
        if not port:
            self._xlog_put("!! 未选择端口", "err")
            return
        try:
            baud = int(self._xbaud_cb.get())
        except ValueError:
            baud = 115200
        try:
            ser = serial.Serial()
            ser.port = port
            ser.baudrate = baud
            ser.timeout = 0.2
            ser.dtr = False
            ser.rts = False
            ser.open()
        except Exception as e:
            self._xlog_put(f"!! 打开 {port} 失败: {e}", "err")
            return
        self._xser = ser
        self._xopen_btn.config(text="关闭串口", bg=BTN_BG)
        self._xport_state.config(text=f"已打开 {port} @ {baud}", fg="#8ae68a")
        self._xlog_put(f"=== 已打开 {port} @ {baud}, 自动进入接收 ===", "mon")
        # 打开即接收: XModem 协议由接收方发 C 主导, 必须立刻启动 worker, 否则 ESP32 等不到 C 超时。
        self._xmodem_start()

    def _xclose_port(self):
        # 先停接收 worker (置 cancel, worker 会在下一轮退出), 再关串口。
        if self._xmodem_running:
            self._xmodem_cancel.set()
            self._xlog_put("=== 停止接收并关闭串口 ===", "warn")
        if self._xser:
            try:
                self._xser.close()
            except Exception:
                pass
            self._xser = None
        self._xmodem_running = False
        self._xopen_btn.config(text="打开串口", bg=SEND_BG)
        self._xport_state.config(text="未打开", fg=MUTED_FG)
        self._xstop_btn.config(state=tk.DISABLED)
        self._xfault_reset()
        for btn in self._xf_buttons:
            btn.config(state=tk.DISABLED)

    def _xopen_logs_dir(self):
        logs_dir = os.path.join(app_dir(), "logs")
        os.makedirs(logs_dir, exist_ok=True)
        try:
            os.startfile(logs_dir)      # Windows: 资源管理器打开
        except Exception as e:
            self._xlog_put(f"!! 打开目录失败: {e}", "err")

    # ---- 接收日志输出 (主线程安全) ----
    def _xlog_put(self, msg, tag=""):
        """向接收日志框追加一行。仅主线程调用 (worker 经 self.q 投递 XMSG 事件)。

        行数超 XMODEM_LOG_MAX_LINES 时删头部旧行 —— Tk Text 的 insert/see 是 O(行数),
        大固件一次升级上千行日志不裁剪会越插越卡。"""
        ts = _now_hms()
        self._xlog.configure(state=tk.NORMAL)
        self._xlog.insert(tk.END, f"[{ts}] {msg}\n", tag or ())
        lines = int(self._xlog.index("end-1c").split(".")[0])
        if lines > XMODEM_LOG_MAX_LINES:
            self._xlog.delete("1.0", f"{lines - XMODEM_LOG_MAX_LINES + 1}.0")
        self._xlog.see(tk.END)
        self._xlog.configure(state=tk.DISABLED)

    # ---- 开始 / 停止 ----
    def _xmodem_start(self):
        if self._xmodem_running:
            return
        if not (self._xser and self._xser.is_open):
            self._xlog_put("!! 串口未打开", "err")
            return
        # 起一个带时间戳的输出文件; 即便中途失败也保留已收到的部分便于排查
        logs_dir = os.path.join(app_dir(), "logs")
        os.makedirs(logs_dir, exist_ok=True)
        ts = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
        self._xmodem_file = os.path.join(logs_dir, f"mcu_fw_{ts}.bin")
        self._xmodem_bytes = 0
        self._xmodem_pkts = 0
        self._xmodem_bad = 0
        self._xmodem_last_id = 0
        self._xmodem_fw_size = 0
        self._xmodem_total_pkts = 0
        self._xmodem_block = 0
        self._xmodem_cancel.clear()
        self._xfault_reset()
        self._xmodem_gen += 1            # 新一代 worker; 旧 worker 退出时若发现自己过代则不投递 DONE
        my_gen = self._xmodem_gen
        self._xmodem_running = True
        self._xstop_btn.config(state=tk.NORMAL)
        self._xbar["value"] = 0
        self._xstat_last = ""
        self._xstat_lbl.config(text="等待 ESP32 发起 OTA…  (0 包 / 0 字节)")
        self._xlog_put(f"=== 接收就绪 → {os.path.basename(self._xmodem_file)} ===", "mon")
        self._xlog_put("等待 ESP32 发 WRITE_OTA_START(0x0801)…", "mon")
        threading.Thread(target=self._xmodem_worker, args=(my_gen,), daemon=True).start()

    def _xmodem_stop(self):
        # 停止 = 停接收 + 关串口 (打开即接收的对称收尾)。
        if self._xser and self._xser.is_open:
            self._xclose_port()

    def _xmodem_ui(self, msg, tag=""):
        """worker 线程 -> 主线程: 投递日志/状态/收尾 (勿在工作线程碰 tk 控件)。"""
        self.q.put(("XMSG", (msg, tag)))

    def _on_xmodem_ui(self, item):
        msg, tag = item
        # 约定: "STAT:" 开头的是里程碑/事件 -> 进日志框 (tag ok); 高频的实时进度
        # 由主线程 _xmodem_tick 轮询计数器刷新, 不再经消息队列, 大固件不刷屏。
        if msg.startswith("STAT:"):
            self._xlog_put(msg[5:], "ok")
        elif msg == "FAULT:on":
            for btn in self._xf_buttons:
                btn.config(state=tk.NORMAL)
        elif msg == "DONE:ok":
            self._xmodem_finish(True)
        elif msg == "DONE:fail":
            self._xmodem_finish(False)
        else:
            self._xlog_put(msg, tag)

    def _xmodem_finish(self, ok):
        self._xmodem_running = False
        self._xstop_btn.config(state=tk.DISABLED)
        for btn in self._xf_buttons:
            btn.config(state=tk.DISABLED)
        self._xfault_reset()
        if ok:
            self._xbar["value"] = 100
            self._xstat_lbl.config(text=f"接收完成 {self._xmodem_pkts} 包 / {self._xmodem_bytes} 字节")
            self._xlog_put(
                f"=== 接收完成: {self._xmodem_pkts} 包 / {self._xmodem_bytes} 字节, "
                f"坏包 {self._xmodem_bad} → {os.path.basename(self._xmodem_file)} ===", "ok")
            self._xlog_put("用外部工具和原始下发固件对比 (certutil -hashfile <file> SHA256)", "mon")
        else:
            self._xstat_lbl.config(text=f"接收中止 {self._xmodem_pkts} 包 / {self._xmodem_bytes} 字节")
            self._xlog_put(
                f"=== 接收中止: 已收 {self._xmodem_pkts} 包 / {self._xmodem_bytes} 字节 ===", "err")

    # ---- XMODEM-CRC 接收状态机 (worker 线程) ----
    def _xmodem_worker(self, my_gen):
        """独立 reader: AT 握手 → XMODEM-CRC 接收。

        两阶段协议 (对端 iot_xmodem_ota.c + xmodem_transmitter.c):
          阶段1 AT 握手 (帧 = 41 54 00 01 | aid2 | len2 | payload | cksum1, cksum=和&0xFF):
            a) 等 ESP32 发 WRITE_OTA_START(0x0801): payload = size(4B BE)+ver_len+ver+crc32(4B BE)+md5
               (流式透传 >1M 固件时 crc32 字段为 0 = 下载未完成尚不可知, 以 md5 校验为准)
            b) 回 WRITE_OTA_START_RSP(0x8801): payload[0]=0 (接受)
            c) 发 READ_OTA_START(0x0802): payload 空 (ESP32 不校验内容, 只看来没来)
            d) 等 READ_OTA_START_RSP(0x8802): payload[0]=1 + size + ver_len + ver + crc32 + md5
          阶段2 XMODEM-CRC (对端 xmodem_transmitter.c):
            收方发 C 启动 → 数据帧 SOH|id|~id|128B|crc_hi|crc_lo (133B, ≤1M 固件) 或
            STX|id|~id|1024B|crc_hi|crc_lo (1029B, XMODEM-1K, >1M 固件) → ACK/NACK → EOT 收尾。
            块大小由首包帧头决定, 收到首包后按实际块大小修正总包数。

        代际守卫: 用户快速"关闭→打开"会起第二个 worker, 旧 worker 退出时若直接投递 DONE
        会污染新 worker 的 UI 状态 (_xmodem_running/按钮)。故退出前比对 my_gen 与
        self._xmodem_gen, 仅当自己是最新一代时才投递 DONE。"""
        SOH, STX, EOT, ACK, NACK, CAN, C = 0x01, 0x02, 0x04, 0x06, 0x15, 0x18, 0x43
        PKT = 128                          # 握手阶段先按 128B 估总包数; 首包到达后按实际块大小修正
        # SOH+id+~id+128B data+crc_hi+crc_lo = 133; STX+id+~id+1024B data+crc_hi+crc_lo = 1029
        FRAME_BY_HEAD = {SOH: 133, STX: 1029}
        # AT 帧的固定头 (41 54 00 01) + 校验和 = 9 字节开销
        AT_HDR = bytes([0x41, 0x54, 0x00, 0x01])

        def at_frame(aid, payload=b""):
            """构造 AT 帧: 41 54 00 01 | aid(2 BE) | len(2 BE) | payload | cksum(和&0xFF)。"""
            n = len(payload)
            body = AT_HDR + bytes([(aid >> 8) & 0xFF, aid & 0xFF,
                                  (n >> 8) & 0xFF, n & 0xFF]) + payload
            return body + bytes([sum(body) & 0xFF])

        def done(ok):
            """代际守卫的收尾: 仅当自己是最新 worker 时才投递 DONE, 避免污染新 worker。"""
            if my_gen == self._xmodem_gen:
                self._xmodem_ui("DONE:ok" if ok else "DONE:fail")

        # 打开输出文件 (二进制); 失败直接收尾
        try:
            fout = open(self._xmodem_file, "wb")
        except Exception as e:
            self._xmodem_ui(f"!! 创建文件失败: {e}", "err")
            done(False)
            return

        ser = self._xser
        buf = bytearray()
        phase = "at"                        # "at" = AT 握手, "xm" = XMODEM 接收
        started = False                     # XMODEM 是否已收到首包
        c_timer = time.monotonic()
        idle_deadline = time.monotonic() + 60.0   # 握手阶段总等待上限
        last_rx = time.monotonic()
        last_preview = 0.0                  # RX 原始字节预览节流: 传输开始后 1s 最多 1 条
        last_pct = -1                       # 进度日志节流: 百分比变化才投一条 (1% 粒度)
        eot_acked = False
        reboot_mode = False
        pid_timer = 0.0
        last_drop_log = 0.0
        # 握手状态: 0=等 WRITE_OTA_START, 1=已回 8801 待发 0802, 2=已发 0802 等 8802, 3=握手完成
        hs = 0

        def send(b):
            try:
                ser.write(bytes([b]))
            except Exception as e:
                self._xmodem_ui(f"!! 发送失败: {e}", "err")

        def send_frame(frame):
            try:
                ser.write(frame)
            except Exception as e:
                self._xmodem_ui(f"!! 发送失败: {e}", "err")

        def send_data_ack():
            nonlocal last_drop_log
            if self._xf_drop_ack.is_set():
                now = time.monotonic()
                if now - last_drop_log >= 1.0:
                    last_drop_log = now
                    self._xmodem_ui("故障注入：已丢弃数据 ACK", "warn")
                return
            send(ACK)

        try:
            while not self._xmodem_cancel.is_set():
                # ── 启动/空闲节拍 ──
                now = time.monotonic()
                if self._xf_can.is_set():
                    self._xf_can.clear()
                    send(CAN)
                    send(CAN)
                    self._xmodem_ui("故障注入：已发送双 CAN", "warn")
                    fout.close()
                    done(False)
                    return
                if self._xf_pid_reboot.is_set():
                    self._xf_pid_reboot.clear()
                    reboot_mode = True
                    buf.clear()
                    pid_timer = 0.0
                    self._xmodem_ui("故障注入：MCU 重启，开始发送 PID 干扰帧", "warn")
                if reboot_mode and now - pid_timer >= 0.5:
                    # READ_PID 带 0x06 载荷，无写身份副作用，用于验证假 ACK 防护。
                    send_frame(at_frame(0x0105, b"\x06"))
                    pid_timer = now
                if phase == "xm" and not started:
                    # XMODEM 启动: 每 1s 发 C, 直到收到第一个 SOH
                    if now - c_timer >= 1.0:
                        send(C)
                        c_timer = now
                    if now > idle_deadline:
                        self._xmodem_ui("!! 等待 ESP32 超时 (未收到 XMODEM 首包)", "err")
                        break
                elif phase == "at" and hs == 1:
                    # 已回 8801, 主动发 READ_OTA_START(0x0802) 请求固件; ESP32 收到才进 XMODEM 发送
                    if now - c_timer >= 0.5:
                        send_frame(at_frame(0x0802, b""))
                        c_timer = now
                if now > idle_deadline and not started:
                    self._xmodem_ui("!! 等待 ESP32 超时 (无 OTA 请求)", "err")
                    break

                # ── 读字节 (短阻塞) ──
                try:
                    n = ser.in_waiting
                    data = ser.read(n if n else 1)
                except Exception as e:
                    self._xmodem_ui(f"!! 串口读失败: {e}", "err")
                    break
                if not data:
                    # 无数据容忍: 必须覆盖 ESP32 断点续传重连窗口 (60s), 详见
                    # XMODEM_IDLE_TIMEOUT_S 注释。期间进度不动是正常的, 不要误报中断。
                    if started and time.monotonic() - last_rx > XMODEM_IDLE_TIMEOUT_S:
                        self._xmodem_ui(f"!! 传输中断 ({XMODEM_IDLE_TIMEOUT_S}s 无数据)", "err")
                        break
                    continue
                last_rx = time.monotonic()
                # 原始 RX 字节流展示: 让用户能直接看到这路串口收到了什么 (排查接线/端口是否选对)。
                # 只显示前 16 字节 hex + 总字节数。握手阶段每条都显示 (确认数据在走);
                # XMODEM 传输开始后降频到 1s 最多 1 条, 否则每块一条会把 UI 队列灌满。
                preview = " ".join("%02X" % b for b in data[:16])
                more = "…" if len(data) > 16 else ""
                t_now = time.monotonic()
                if not started or t_now - last_preview >= 1.0:
                    last_preview = t_now
                    self._xmodem_ui(f"RX<{len(data)}B> {preview}{more}", "mon")
                if reboot_mode:
                    continue
                buf.extend(data)

                # ── 阶段1: AT 握手 ──
                if phase == "at":
                    while True:
                        fi, ftotal, complete = self._find_at_frame(buf)
                        if fi < 0:
                            # 无可信 AT 帧头。OTA 期间 UART1 只有 AT 帧, 字节要么是
                            # 分片到达的帧头前缀(如先到 1 字节 41), 要么是帧间杂散。
                            # 关键: 不能逐字节丢——分片帧头(41 / 41 54 / 41 54 00)会被
                            # 当杂字节丢掉, 后续字节再也拼不回 41 54 00 01, 整帧重组
                            # 失败, 表现为"收到数据但握手超时"。保留末尾最多 4 字节
                            # (完整 AT 帧头 41 54 00 01)等下一轮拼回。
                            if hs >= 2:
                                # 已发 READ_OTA_START, 对端可能直接进 XMODEM 发数据帧;
                                # SOH=128B 块 (≤1M 固件), STX=1024B 块 (XMODEM-1K, >1M 固件)。
                                # 防误判: 大固件握手帧 payload 可能含 0x01/0x02 (如 16MB
                                # size=0x01000000 首字节就是 0x01)。若该字节前面有 AT 帧头
                                # 41 54, 说明它是 AT 帧的一部分, 不能切阶段。
                                idx_soh = buf.find(SOH) if SOH in buf else -1
                                idx_stx = buf.find(STX) if STX in buf else -1
                                if idx_soh >= 0 or idx_stx >= 0:
                                    k = (idx_soh if (idx_soh >= 0 and
                                                     (idx_stx < 0 or idx_soh < idx_stx))
                                         else idx_stx)
                                    if b"\x41\x54" not in buf[:k]:
                                        del buf[:k]
                                        phase = "xm"
                                        idle_deadline = time.monotonic() + 60.0
                                        c_timer = time.monotonic()
                                        self._xmodem_ui("FAULT:on")
                                        self._xmodem_ui("ESP32 进入 XMODEM 发送, 启动接收", "mon")
                                        break
                            if len(buf) > 4:
                                del buf[:-4]   # 丢前段杂字节, 留末尾 ≤4 字节作帧头前缀
                            break             # 等下一轮 read 拼回
                        if not complete:
                            break            # 帧未收全, 等下一轮
                        aid = (buf[fi + 4] << 8) | buf[fi + 5]
                        plen = (buf[fi + 6] << 8) | buf[fi + 7]
                        payload = bytes(buf[fi + 8:fi + 8 + plen])
                        del buf[:fi + ftotal]

                        if aid == 0x0801 and hs == 0:
                            # WRITE_OTA_START: 解出 size/version/crc32, 回 8801 接受
                            fw_size = struct.unpack(">I", payload[:4])[0] if len(payload) >= 4 else 0
                            self._xmodem_fw_size = fw_size
                            # 总包数 = ceil(fw_size / 128); 0 字节时记 0, UI 显示成 "0 包"
                            self._xmodem_total_pkts = (fw_size + PKT - 1) // PKT if fw_size > 0 else 0
                            self._xmodem_ui(
                                f"STAT:收到 WRITE_OTA_START, 固件 {fw_size} 字节 "
                                f"({self._xmodem_total_pkts} 包), 回复接受")
                            send_frame(at_frame(0x8801, bytes([0x00])))
                            hs = 1
                            c_timer = time.monotonic()
                            idle_deadline = time.monotonic() + 60.0
                        elif aid == 0x8802 and hs >= 1:
                            # READ_OTA_START_RSP: 握手完成, 切 XMODEM
                            self._xmodem_ui("收到 READ_OTA_START_RSP, 握手完成", "mon")
                            hs = 3
                            phase = "xm"
                            idle_deadline = time.monotonic() + 60.0
                            c_timer = time.monotonic()
                            self._xmodem_ui("FAULT:on")
                            self._xmodem_ui("等待 XMODEM 首包… (每 1s 发 C)", "mon")
                            break
                        else:
                            self._xmodem_ui(f"!! 握手阶段收到未预期 aid=0x{aid:04X}", "warn")
                    continue

                # ── 阶段2: XMODEM-CRC 接收 ──
                # 循环条件用 while buf: 而非 len(buf)>=FRAME —— EOT/CAN 是单字节
                # 控制符, 最后一个数据包后 buf 里只剩 0x04, 若要求满 133 字节才进循环,
                # EOT 永远得不到处理, 表现为"收完全部数据却 30s 后报传输中断"。
                while buf:
                    head = buf[0]
                    if head == EOT:
                        del buf[:1]
                        if self._xf_eot_nack.is_set():
                            self._xf_eot_nack.clear()
                            send(NACK)
                            self._xmodem_ui("故障注入：首次 EOT 已回复 NACK", "warn")
                            continue
                        if self._xf_eot_no_ack.is_set():
                            self._xmodem_ui("故障注入：已丢弃 EOT ACK", "warn")
                            continue
                        send(ACK)
                        eot_acked = True
                        self._xmodem_ui(
                            f"STAT:完成 {self._xmodem_pkts} 包 / {self._xmodem_bytes} 字节")
                        done(True)
                        fout.close()
                        return
                    if head == CAN:
                        del buf[:1]
                        self._xmodem_ui("!! 对端 CAN 中止", "err")
                        fout.close()
                        done(False)
                        return
                    if head not in FRAME_BY_HEAD:
                        # 帧头错位: 丢1字节重新对齐 (可能是线路噪声)
                        del buf[:1]
                        continue
                    frame_len = FRAME_BY_HEAD[head]
                    if len(buf) < frame_len:
                        break               # 数据帧未收全, 等下一轮
                    # 已确认首字节是 SOH/STX 且收满一帧 -> XMODEM 传输已开始。置 started 并
                    # 刷新 idle_deadline, 否则启动节拍的 "未收到首包" 30s 超时会误杀
                    # 正在进行的传输 (分片慢/重发都会让首包校验晚于切阶段后 30s)。
                    if not started:
                        started = True
                        idle_deadline = time.monotonic() + 60.0
                    # 块大小由帧头定: SOH=128B / STX=1024B (XMODEM-1K, >1M 固件)。
                    # 首包确定后修正总包数 (握手时是按 128B 估的, 进度百分比才准)。
                    pkt_len = 128 if head == SOH else 1024
                    if pkt_len != self._xmodem_block:
                        self._xmodem_block = pkt_len
                        if self._xmodem_fw_size > 0:
                            self._xmodem_total_pkts = (self._xmodem_fw_size + pkt_len - 1) // pkt_len
                        self._xmodem_ui(
                            f"XMODEM-{'1K' if pkt_len == 1024 else '128'} 模式 "
                            f"(块 {pkt_len}B, 共 {self._xmodem_total_pkts} 包)", "mon")
                    pkt = bytes(buf[:frame_len])
                    pid = pkt[1]
                    pid_inv = pkt[2]
                    payload = pkt[3:3 + pkt_len]
                    crc_hi = pkt[3 + pkt_len]
                    crc_lo = pkt[3 + pkt_len + 1]
                    del buf[:frame_len]

                    # 校验: id 互补 + CRC16 (多项式 0x1021, 初值 0, 高字节在前)
                    if pid_inv != (0xFF - pid) & 0xFF:
                        self._xmodem_bad += 1
                        self._xmodem_ui(f"!! 包 {pid}: id 互补校验错, NACK", "err")
                        send(NACK)
                        continue
                    crc = (crc_hi << 8) | crc_lo
                    calc = self._crc16_xmodem(payload)
                    if crc != calc:
                        self._xmodem_bad += 1
                        self._xmodem_ui(
                            f"!! 包 {pid}: CRC 错 (收 {crc:04X} 算 {calc:04X}), NACK", "err")
                        send(NACK)
                        continue
                    if self._xf_nack_once.is_set():
                        self._xf_nack_once.clear()
                        self._xmodem_bad += 1
                        self._xmodem_ui(f"故障注入：包 {pid} 已回复 NACK", "warn")
                        send(NACK)
                        continue

                    # 序号处理: 首包以收到的 id 为基准; 之后只接受"下一个期望 id",
                    # 重复则只 ACK 不写。回绕规则必须与发送方 xmodem_transmitter.c:192-196
                    # 一致: 0xFF -> 0x01 (跳过 0x00), 不是模 256 到 0x00。否则 >255 包
                    # (>32KB) 的固件在第 256 包处必然 NACK 死循环到发送方 CAN 中止。
                    if self._xmodem_pkts == 0:
                        # 发送方首包 id 恒为 1; 若因噪声丢首包而从重发包开始, pid 仍会是 1。
                        # 若收到 pid!=1 的首包(异常), 记 warn 但仍以其为基准, 避免整体失败。
                        if pid != 1:
                            self._xmodem_ui(f"!! 首包 id={pid} (期望 1), 仍以其为基准", "warn")
                        self._xmodem_last_id = pid
                        is_dup = False
                    elif pid == self._xmodem_last_id:
                        is_dup = True
                    else:
                        expect = 0x01 if self._xmodem_last_id == 0xFF else self._xmodem_last_id + 1
                        if pid == expect:
                            self._xmodem_last_id = pid
                            is_dup = False
                        else:
                            self._xmodem_bad += 1
                            self._xmodem_ui(
                                f"!! 包 {pid}: 序号跳变 (期望 {expect}), NACK", "err")
                            send(NACK)
                            continue

                    if not is_dup:
                        # 末包不足 128 字节时, 发方用 0x1A 填充补齐 (XMODEM 标准行为)。
                        # 按固件实际大小截断写入, 避免把填充字节写盘导致文件比原始
                        # 固件多出尾部填充 (实测末包会多 0x1A 0x1A)。fw_size 未知(=0)
                        # 时退化为全量写。
                        if self._xmodem_fw_size > 0:
                            remain = self._xmodem_fw_size - self._xmodem_bytes
                            if remain <= 0:
                                send_data_ack()
                                continue
                            payload = payload[:remain]
                        fout.write(payload)
                        self._xmodem_bytes += len(payload)
                        self._xmodem_pkts += 1
                        # 进度里程碑: 只投百分比变化的条目 (最多 ~101 条/次升级)。
                        # 状态栏/进度条的实时刷新由主线程 _xmodem_tick 轮询计数器,
                        # 不占消息队列, 大固件不会把 UI 线程拖卡。
                        tot = self._xmodem_total_pkts
                        if tot > 0:
                            pct = min(100, self._xmodem_pkts * 100 // tot)
                            if pct != last_pct:
                                last_pct = pct
                                self._xmodem_ui(
                                    f"STAT:接收中 {self._xmodem_pkts}/{tot} 包 "
                                    f"({pct}%) / {self._xmodem_bytes} 字节")
                        else:
                            self._xmodem_ui(
                                f"STAT:接收中 {self._xmodem_pkts} 包 / {self._xmodem_bytes} 字节")
                    send_data_ack()

            # 取消或异常退出
            if not eot_acked:
                fout.close()
                done(False)
        except Exception as e:
            try:
                fout.close()
            except Exception:
                pass
            self._xmodem_ui(f"!! 接收异常: {e}", "err")
            done(False)

    @staticmethod
    def _crc16_xmodem(data):
        """XMODEM-CRC16: 多项式 0x1021, 初值 0x0000, 无翻转/无异或输出 (高字节先发)。
        对齐 xmodem.c xmodem_calculate_crc。查表实现: 每字节 1 次查表+异或, 取代逐位 8 次循环。"""
        crc = 0
        tbl = _CRC16_XMODEM_TABLE
        for b in data:
            crc = ((crc << 8) & 0xFFFF) ^ tbl[(crc >> 8) ^ b]
        return crc

    def _build_factory_page(self, parent):
        parent.configure(bg=BG_COLOR)
        parent.grid_rowconfigure(1, weight=1)
        parent.grid_columnconfigure(0, weight=0, minsize=360)
        parent.grid_columnconfigure(1, weight=1)

        def card(par):
            return tk.Frame(par, bg=PANEL_BG, highlightthickness=1,
                            highlightbackground=ENTRY_BORDER, highlightcolor=ENTRY_BORDER_FOCUS)

        # ── 顶部卡片: 标题 + WiFi 配置 + 启动 + 总判定徽章 ──
        header = card(parent)
        header.grid(row=0, column=0, columnspan=2, sticky="ew", padx=12, pady=(12, 6))
        header.grid_columnconfigure(3, weight=1)   # 中间留白, 把判定徽章推到最右

        tk.Label(header, text="产测", bg=PANEL_BG, fg=FG_COLOR, font=("", 15, "bold")
                 ).grid(row=0, column=0, rowspan=2, sticky="w", padx=(16, 22), pady=14)

        wifi = tk.Frame(header, bg=PANEL_BG)
        wifi.grid(row=0, column=1, rowspan=2, sticky="w", pady=12)
        tk.Label(wifi, text="WiFi名", bg=PANEL_BG, fg=MUTED_FG, font=("", 10)
                 ).grid(row=0, column=0, sticky="e", padx=(0, 8), pady=3)
        tk.Entry(wifi, textvariable=self.ft_ssid_var, width=22, bg=ENTRY_BG, fg=FG_COLOR,
                 insertbackground=FG_COLOR, relief=tk.FLAT, highlightthickness=1,
                 highlightbackground=ENTRY_BORDER, highlightcolor=ENTRY_BORDER_FOCUS, font=("", 11)
                 ).grid(row=0, column=1, sticky="w", ipady=3)
        tk.Label(wifi, text="密码", bg=PANEL_BG, fg=MUTED_FG, font=("", 10)
                 ).grid(row=1, column=0, sticky="e", padx=(0, 8), pady=3)
        tk.Entry(wifi, textvariable=self.ft_pwd_var, width=22, bg=ENTRY_BG, fg=FG_COLOR,
                 insertbackground=FG_COLOR, relief=tk.FLAT, highlightthickness=1,
                 highlightbackground=ENTRY_BORDER, highlightcolor=ENTRY_BORDER_FOCUS, font=("", 11)
                 ).grid(row=1, column=1, sticky="w", ipady=3)

        self._ft_start_btn = tk.Button(header, text="启动产测", command=self._factory_start,
                                       bg=SEND_BG, fg="white", activebackground=SEND_ACTIVE,
                                       activeforeground="white", relief=tk.FLAT, bd=0,
                                       highlightthickness=0, cursor="hand2",
                                       font=("", 13, "bold"), width=10)
        self._hover_button(self._ft_start_btn, SEND_BG, SEND_ACTIVE)
        self._ft_start_btn.grid(row=0, column=2, rowspan=2, padx=24, ipady=10)

        badge = tk.Frame(header, bg=BG_COLOR, highlightthickness=2, highlightbackground=ENTRY_BORDER)
        badge.grid(row=0, column=4, rowspan=2, sticky="e", padx=(0, 16), pady=12)
        self._ft_verdict = tk.Label(badge, text="未测试", bg=BG_COLOR, fg=MUTED_FG,
                                    font=("", 22, "bold"), width=8, pady=10)
        self._ft_verdict.pack(padx=4)

        # ── 左列卡片: 步骤 + 人工判定 ──
        left = card(parent)
        left.grid(row=1, column=0, sticky="nsew", padx=(12, 6), pady=6)
        tk.Label(left, text="产测步骤", bg=PANEL_BG, fg=FG_COLOR, font=("", 12, "bold")
                 ).pack(anchor="w", padx=16, pady=(14, 8))

        steps = tk.Frame(left, bg=PANEL_BG)
        steps.pack(fill=tk.X, padx=16)
        steps.grid_columnconfigure(2, weight=1)
        self._ft_step_lbls = {}
        self._ft_step_dots = {}
        step_defs = [("version", "① 固件版本"), ("enter", "② 进入产测"),
                     ("wifi_send", "③ 下发 WiFi"), ("wifi_conn", "④ WiFi 连接"),
                     ("loop", "⑤ 回环 (MIC+SPK)")]
        for i, (key, name) in enumerate(step_defs):
            dot = tk.Label(steps, text="●", bg=PANEL_BG, fg=MUTED_FG, font=("", 11))
            dot.grid(row=i, column=0, sticky="w", pady=5)
            tk.Label(steps, text=name, bg=PANEL_BG, fg=FG_COLOR, anchor="w", font=("", 11)
                     ).grid(row=i, column=1, sticky="w", padx=(8, 16))
            lbl = tk.Label(steps, text="—", bg=PANEL_BG, fg=MUTED_FG, anchor="w", font=("", 11))
            lbl.grid(row=i, column=2, sticky="w")
            self._ft_step_lbls[key] = lbl
            self._ft_step_dots[key] = dot

        tk.Frame(left, bg=ENTRY_BORDER, height=1).pack(fill=tk.X, padx=16, pady=(14, 10))

        tk.Label(left, text="人工判定", bg=PANEL_BG, fg=FG_COLOR, font=("", 12, "bold")
                 ).pack(anchor="w", padx=16)
        self._ft_manual_hint = tk.Label(left, text="(回环步骤时启用)", bg=PANEL_BG,
                                        fg=MUTED_FG, font=("", 10), wraplength=320, justify="left")
        self._ft_manual_hint.pack(anchor="w", padx=16, pady=(4, 10))
        mbtns = tk.Frame(left, bg=PANEL_BG)
        mbtns.pack(anchor="w", padx=16, pady=(0, 16))
        self._ft_ok_btn = tk.Button(mbtns, text="✓ 正常", command=lambda: self._factory_manual(True),
                                    width=11, bg=SEND_BG, fg="white", relief=tk.FLAT, bd=0,
                                    activebackground=SEND_ACTIVE, activeforeground="white",
                                    cursor="hand2", font=("", 11, "bold"), state=tk.DISABLED)
        self._hover_button(self._ft_ok_btn, SEND_BG, SEND_ACTIVE)
        self._ft_ok_btn.pack(side=tk.LEFT, padx=(0, 10), ipady=6)
        self._ft_ng_btn = tk.Button(mbtns, text="✗ 异常", command=lambda: self._factory_manual(False),
                                    width=11, bg=LEVEL_COLOR["E"], fg="white", relief=tk.FLAT, bd=0,
                                    activebackground="#c94040", activeforeground="white",
                                    cursor="hand2", font=("", 11, "bold"), state=tk.DISABLED)
        self._hover_button(self._ft_ng_btn, LEVEL_COLOR["E"], "#c94040")
        self._ft_ng_btn.pack(side=tk.LEFT, ipady=6)

        # ── 维护: 独立的恢复出厂设置 (随时手动触发, 发完即走不等重启) ──
        tk.Frame(left, bg=ENTRY_BORDER, height=1).pack(fill=tk.X, padx=16, pady=(4, 10))
        tk.Label(left, text="维护", bg=PANEL_BG, fg=FG_COLOR, font=("", 12, "bold")
                 ).pack(anchor="w", padx=16)
        self._ft_reset_btn = tk.Button(left, text="恢复出厂设置", command=self._factory_reset_now,
                                       bg=LOOP_BG, fg="white", relief=tk.FLAT, bd=0,
                                       activebackground=LOOP_ACTIVE, activeforeground="white",
                                       cursor="hand2", font=("", 11, "bold"))
        self._hover_button(self._ft_reset_btn, LOOP_BG, LOOP_ACTIVE)
        self._ft_reset_btn.pack(anchor="w", padx=16, pady=(6, 16), ipady=6, ipadx=18)

        # ── 右列卡片: 进度日志 ──
        right = card(parent)
        right.grid(row=1, column=1, sticky="nsew", padx=(6, 12), pady=6)
        tk.Label(right, text="产测进度", bg=PANEL_BG, fg=FG_COLOR, font=("", 12, "bold")
                 ).pack(anchor="w", padx=16, pady=(14, 8))
        logwrap = tk.Frame(right, bg=PANEL_BG)
        logwrap.pack(fill=tk.BOTH, expand=True, padx=16, pady=(0, 16))
        self._ft_log = tk.Text(logwrap, bg=BG_COLOR, fg=FG_COLOR, relief=tk.FLAT,
                               font=("Consolas", 10), state=tk.DISABLED, wrap=tk.WORD,
                               highlightthickness=1, highlightbackground=ENTRY_BORDER,
                               highlightcolor=ENTRY_BORDER_FOCUS,
                               padx=8, pady=6, spacing1=1, spacing3=1,
                               selectbackground=SEL_BG, selectforeground=FG_COLOR)
        self._ft_log.pack(fill=tk.BOTH, expand=True)

    def _factory_manual(self, result):
        """SPK/MIC 人工判定按钮回调 (主线程): 唤醒等待中的 worker。"""
        self._factory_manual_result = result
        self._factory_manual_evt.set()

    # ---- 主线程: 消费 worker 投递的 UI 更新 ----
    def _on_factory_ui(self, item):
        kind = item[0]
        if kind == "step":
            _, key, state, text = item
            color = {"run": "#ffc06e", "ok": "#8ae68a",
                     "ng": "#ff8585", "idle": "#888888"}.get(state, "#888888")
            lbl = self._ft_step_lbls.get(key)
            if lbl:
                lbl.config(text=text, fg=color)
            dot = self._ft_step_dots.get(key)
            if dot:
                dot.config(fg=color)
        elif kind == "verdict":
            m = {"testing": ("测试中…", "#ffc06e"), "PASS": ("PASS", "#8ae68a"),
                 "FAIL": ("FAIL", "#ff8585"), "idle": ("未测试", "#888888")}
            t, c = m.get(item[1], ("?", "#888888"))
            self._ft_verdict.config(text=t, fg=c)
        elif kind == "log":
            ts = _now_hms()
            self._ft_log.configure(state=tk.NORMAL)
            self._ft_log.insert(tk.END, f"[{ts}] {item[1]}\n")
            self._ft_log.see(tk.END)
            self._ft_log.configure(state=tk.DISABLED)
        elif kind == "manual":
            self._ft_manual_hint.config(text=item[1])
            self._ft_ok_btn.config(state=tk.NORMAL)
            self._ft_ng_btn.config(state=tk.NORMAL)
        elif kind == "manual_done":
            self._ft_manual_hint.config(text="")
            self._ft_ok_btn.config(state=tk.DISABLED)
            self._ft_ng_btn.config(state=tk.DISABLED)
        elif kind == "finish":
            self._factory_running = False
            self._ft_start_btn.config(text="启动产测", state=tk.NORMAL,
                                      bg=SEND_BG, activebackground=SEND_ACTIVE)

    def _factory_ui(self, item):
        """worker 线程 -> 主线程: 所有 UI 更新经队列, worker 不碰 tk 控件。"""
        self.q.put(("FACTORY", item))

    # ---- 启动 / 停止 (主线程) ----
    def _factory_start(self):
        if self._factory_running:      # 运行中再点 = 请求停止
            self._factory_cancel.set()
            self._emit_monitor("=== 请求停止产测 ===")
            return
        ssid = self.ft_ssid_var.get().strip()
        pwd = self.ft_pwd_var.get()
        if not ssid or not pwd:
            messagebox.showerror("产测", "请先填写 WiFi 名和密码")
            return
        if len(ssid.encode("utf-8")) > FT_SSID_MAX:
            messagebox.showerror("产测", f"WiFi 名超长 (UTF-8 最多 {FT_SSID_MAX} 字节)")
            return
        if len(pwd.encode("utf-8")) > FT_PWD_MAX:
            messagebox.showerror("产测", f"WiFi 密码超长 (最多 {FT_PWD_MAX} 字节)")
            return
        if self._tool_running or self._lota_running:
            messagebox.showwarning("产测", "有编译/烧录/US673 升级任务在运行, 请稍候")
            return
        if not (self.ser and self.connected):
            messagebox.showwarning("产测", "串口未连接, 请先在调试界面连接设备")
            return
        if self.loop_flag.is_set():        # 停掉循环发送, 独占串口
            self.loop_flag.clear()
            self._sync_loop_controls()
        loop_thread = self._loop_thread
        if loop_thread and loop_thread.is_alive():
            loop_thread.join(timeout=1.0)
            if loop_thread.is_alive():
                messagebox.showwarning("产测", "循环发送线程尚未退出, 请稍后重试")
                return
        self._save_factory_cfg()
        # 重置 UI (主线程内直接操作)
        for lbl in self._ft_step_lbls.values():
            lbl.config(text="—", fg="#888888")
        for dot in self._ft_step_dots.values():
            dot.config(fg="#666666")
        self._ft_verdict.config(text="测试中…", fg="#ffc06e")
        self._ft_log.configure(state=tk.NORMAL)
        self._ft_log.delete("1.0", tk.END)
        self._ft_log.configure(state=tk.DISABLED)
        self._ft_ok_btn.config(state=tk.DISABLED)
        self._ft_ng_btn.config(state=tk.DISABLED)
        self._ft_manual_hint.config(text="")
        self._factory_running = True
        self._factory_cancel.clear()
        self._ft_start_btn.config(text="停止产测", bg=LOOP_BG, activebackground=LOOP_ACTIVE)
        threading.Thread(target=self._factory_worker, args=(ssid, pwd), daemon=True).start()

    # ---- worker 辅助 ----
    @staticmethod
    def _factory_wifi_payload(ssid, pwd):
        """0F02 payload: [ssid_len][ssid utf-8][pwd_len][pwd utf-8]。"""
        s = ssid.encode("utf-8")
        p = pwd.encode("utf-8")
        return bytes([len(s)]) + s + bytes([len(p)]) + p

    @staticmethod
    def _parse_version(s):
        """'2.1.1' / 'V2.1.1-dirty' -> (2,1,1); 解析不出三段版本号返回 None。"""
        if not s:
            return None
        m = re.search(r"(\d+)\.(\d+)\.(\d+)", s)
        return tuple(int(g) for g in m.groups()) if m else None

    def _factory_send_at(self, aid, payload=b""):
        try:
            self.ser.write(self._lota_frame(aid, payload))
            return True
        except Exception as e:
            self._factory_ui(("log", f"!! 发送失败: {e}"))
            return False

    def _factory_wait_resp(self, expect_aid, timeout):
        """从回包队列等匹配 expect_aid 的帧, 返回 payload(bytes); 超时/取消返回 None。"""
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if self._factory_cancel.is_set():
                return None
            try:
                aid, payload = self._factory_resp_queue.get(timeout=0.1)
            except queue.Empty:
                continue
            if aid == expect_aid:
                return payload
            # 非期望回包(其它命令/乱序): 忽略, 继续等
        return None

    def _factory_query(self, req_aid, timeout, payload=b""):
        """drain 陈旧回帧 -> 发命令 -> 等对应 rsp。发送失败或超时返回 None。
        每次查询前清空队列, 避免同 aid 命令(如音频 0F06 播/停)串用上一条的回帧。"""
        while not self._factory_resp_queue.empty():
            try:
                self._factory_resp_queue.get_nowait()
            except queue.Empty:
                break
        if not self._factory_send_at(req_aid, payload):
            return None
        return self._factory_wait_resp(req_aid | FT_RSP_BIT, timeout)

    def _factory_wait_manual(self, hint, timeout=FT_MANUAL_TIMEOUT):
        """启用人工判定按钮并阻塞等待; 返回 True/False, 超时或取消返回 None。"""
        self._factory_manual_evt.clear()
        self._factory_manual_result = None
        self._factory_ui(("manual", hint))
        end = time.monotonic() + timeout
        result = None
        while time.monotonic() < end:
            if self._factory_cancel.is_set():
                break
            if self._factory_manual_evt.wait(0.1):
                result = self._factory_manual_result
                break
        self._factory_ui(("manual_done",))
        return result

    def _factory_sleep(self, sec):
        """可被取消打断的 sleep。"""
        end = time.monotonic() + sec
        while time.monotonic() < end:
            if self._factory_cancel.is_set():
                return
            time.sleep(0.05)

    def _factory_reset_now(self):
        """独立按钮 (主线程): 手动发一次恢复出厂 (0x0203)。无回包、触发重启,
        发完即走——不等重启回连 (等重启太慢)。设备会自行重启, reader 线程按需重连。"""
        if not (self.ser and self.connected):
            messagebox.showwarning("恢复出厂", "串口未连接, 请先在调试界面连接设备")
            return
        if self._factory_running:
            messagebox.showwarning("恢复出厂", "产测进行中, 请先停止产测再操作")
            return
        if not messagebox.askyesno("恢复出厂设置",
                                   "将向设备下发恢复出厂 (0x0203), 设备会立即重启并清除配置。\n确认执行?"):
            return
        try:
            self.ser.write(self._lota_frame(FT_FACTORY_RESET))
            self._emit_monitor("=== 已下发恢复出厂设置 (0203), 设备将重启 ===")
        except Exception as e:
            messagebox.showerror("恢复出厂", f"发送失败: {e}")

    def _factory_finish(self, results):
        passed = results["wifi"] and results["loop"]
        self._factory_ui(("verdict", "PASS" if passed else "FAIL"))
        self._factory_ui(("log", f"=== 产测结束: {'PASS' if passed else 'FAIL'}"
                                 f"  (wifi={results['wifi']} loop={results['loop']}) ==="))
        self._factory_ui(("finish", passed))

    # ---- 产测流程状态机 (worker 线程) ----
    def _factory_worker(self, ssid, pwd):
        F = self._factory_ui
        results = {"wifi": False, "loop": False}
        try:
            # ① 读固件版本 + 版本门槛 (低于 FT_MIN_VERSION 不支持, 直接终止)
            F(("step", "version", "run", "查询中…"))
            F(("log", "→ 0F03 读固件版本"))
            r = self._factory_query(FT_READ_VERSION, FT_RESP_TIMEOUT)
            ver = r.decode("utf-8", "replace").strip() if r is not None else ""
            v = self._parse_version(ver)
            if v is None:
                F(("step", "version", "ng", "无响应/无法解析"))
                F(("log", f"✗ 未读到有效版本 (需 ≥{FT_MIN_VERSION_STR}), 终止"))
                return
            if v < FT_MIN_VERSION:
                F(("step", "version", "ng", f"{ver} 不支持"))
                F(("log", f"✗ 固件 {ver} 低于 {FT_MIN_VERSION_STR}, 不支持, 终止"))
                return
            F(("step", "version", "ok", ver))
            F(("log", f"固件版本: {ver}  (≥{FT_MIN_VERSION_STR} OK)"))
            if self._factory_cancel.is_set():
                return

            # ② 进入产测
            F(("step", "enter", "run", "发送中…"))
            F(("log", "→ 0F01 进入产测"))
            r = self._factory_query(FT_ENTER, FT_RESP_TIMEOUT)
            if r is None or len(r) < 1 or r[0] != 0:
                F(("step", "enter", "ng", "无响应/失败"))
                F(("log", "✗ 进入产测失败, 终止"))
                return
            F(("step", "enter", "ok", "OK"))
            if self._factory_cancel.is_set():
                return

            # ③ 下发 WiFi
            F(("step", "wifi_send", "run", "发送中…"))
            F(("log", f"→ 0F02 下发 WiFi  ssid={ssid}"))
            r = self._factory_query(FT_WRITE_WIFI, FT_RESP_TIMEOUT,
                                    self._factory_wifi_payload(ssid, pwd))
            if r is None or len(r) < 1 or r[0] != 0:
                F(("step", "wifi_send", "ng", "参数错/无响应"))
                F(("log", "✗ 下发 WiFi 失败, 终止"))
                return
            F(("step", "wifi_send", "ok", "OK"))

            # ④ 轮询 WiFi 连接状态 (由设备验证密码是否正确)
            F(("step", "wifi_conn", "run", "连接中…"))
            F(("log", f"→ 0F04 轮询 WiFi 状态 (最长 {int(FT_WIFI_TIMEOUT)}s)"))
            end = time.monotonic() + FT_WIFI_TIMEOUT
            connected = False
            while time.monotonic() < end and not self._factory_cancel.is_set():
                # 串口或设备连接任一失效时立即结束，不能继续显示正在连接。
                if not (self.ser and self.connected):
                    F(("step", "wifi_conn", "ng", "设备离线"))
                    F(("log", "✗ ESP32 已离线，停止等待 WiFi"))
                    return
                r = self._factory_query(FT_READ_WIFI, FT_RESP_TIMEOUT)
                st = r[0] if (r and len(r) >= 1) else None
                if st == FT_WIFI_CONNECTED:
                    connected = True
                    break
                if st == FT_WIFI_FAILED:
                    F(("log", "✗ WiFi 连接失败 (密码或 SSID 错误?)"))
                    break
                self._factory_sleep(FT_WIFI_POLL_SEC)   # 2=连接中 / 1=断开 / None: 继续轮询
            results["wifi"] = connected
            F(("step", "wifi_conn", "ok" if connected else "ng",
               "已连接" if connected else "失败/超时"))
            F(("log", "✓ WiFi 已连接" if connected else "✗ WiFi 未连接"))
            if self._factory_cancel.is_set():
                return

            # ⑤ 回环 (MIC+SPK): 直接进回环 (不再先播 1K), 人工确认
            if not self._factory_cancel.is_set():
                F(("step", "loop", "run", "回环, 请对 MIC 说话"))
                F(("log", "→ 0F06 回环, 对 MIC 说话, 听扬声器是否有回放"))
                self._factory_query(FT_AUDIO, FT_RESP_TIMEOUT, bytes([FT_AUDIO_LOOP]))
                ok = self._factory_wait_manual("对 MIC 说话是否有回放? 点 正常 / 异常")
                self._factory_send_at(FT_AUDIO, bytes([FT_AUDIO_STOP]))   # 停回环
                results["loop"] = bool(ok)
                F(("step", "loop", "ok" if ok else "ng", "正常" if ok else "异常/未确认"))
                F(("log", "✓ 回环正常" if ok else "✗ 回环异常/未确认"))
        except Exception as e:
            F(("log", f"!! 产测异常: {e}"))
        finally:
            # 兜底停播 (中途取消时设备可能仍在播)
            try:
                if self.ser and self.connected:
                    self.ser.write(self._lota_frame(FT_AUDIO, bytes([FT_AUDIO_STOP])))
            except Exception:
                pass
            self._factory_finish(results)


if __name__ == "__main__":
    SerialMonitor().mainloop()
