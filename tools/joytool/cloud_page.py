#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
JOYTOOL JOYINSIDE 页 —— 模拟 ESP32 连接 JOYINSIDE AI 对话云。

作为 CloudPage(tk.Frame) 嵌入主窗口, 与串口助手页融合为一个工具。
只连 JOYINSIDE: deviceId 用设备 SN (空片场景填 MAC)。依赖 requests + websocket-client。
"""

import os
import re
import sys
import json
import queue
import threading
import datetime
import tempfile
import time

import tkinter as tk
from tkinter import ttk, messagebox

import theme
from joyinside import config as cfg_mod
from widgets import controls
from widgets.scroll_frame import ScrollFrame
from widgets.scrollbar import SlimScrollbar
from widgets.splitter import HANDLE_SIZE, Splitter

REFRESH_MS = 50                 # 事件泵高频节拍：连云/合成/播书时用
IDLE_REFRESH_MS = 200           # 事件泵空闲节拍：什么都没在跑时用
LOG_MAX_LINES = 8000
MAX_VIEW_LINES = 6000

# 页面上下分栏：上面是控制区（凭证/对话/合成三张卡），下面是日志区。
# 这个比例只是「首次布局前」的初值：分栏拿到真实高度后由 _on_split_configure 按控制区
# 内容的实际请求高度重算（夹在 0.50~0.78），所以 DPI 放大或字号变化时不会把 TTS 按钮压到
# 折叠线以下。日志区最小 140 像素，仍留得下标题加几行日志。
PAGE_SPLIT_RATIO = 0.58
CONTROLS_MIN_HEIGHT = 260       # 上部控制区最小高度（像素）
LOG_MIN_HEIGHT = 140            # 下部日志区最小高度（像素）


def _synth_output_path(out_dir, text):
    """按合成文本生成不冲突的 mp3 文件路径。"""
    name = re.sub(r'[<>:"/\\|?*\x00-\x1f]', "_", text).strip().rstrip(" .") or "tts"
    stem = name[:-4] if name.lower().endswith(".mp3") else name
    path = os.path.join(out_dir, stem + ".mp3")
    index = 2
    while os.path.exists(path):
        path = os.path.join(out_dir, f"{stem}_{index}.mp3")
        index += 1
    return path


# 边收边播预缓冲: 收集到该字节数 (约 2.5s mp3) 才开始播放。
# 太小 -> SDL 读到文件 EOF 提前停, 重启会重复开头; 太大 -> 首字延迟升高。
TTS_START_THRESHOLD = 8192

# 已知音色表: voiceId -> 中文名 (来源: vocal.jd.com/tts-tools-fszn 正式环境音色列表,
# 2026-08 抓取)。连接时从 CFG_BOT_EVENT 自动学习补充。
TIMBRES = {
    '40566': '老年',
    '40565': '萌音女童-花花酱-fast',
    '40502': '元萝卜专用-童声',
    '40503': '青年-甜美型',
    '32010': 'F09-Merge-Happy-ZH-EN',
    '40261': '童趣机械',
    '40491': '张仲景',
    '40490': '猪小弟',
    '40489': '猪二哥',
    '40488': '猪大哥',
    '40487': '猪八戒-学而思专用',
    '40486': '唐僧',
    '40485': '孙悟空-学而思专用',
    '40484': '沙和尚',
    '40483': '哪吒-粗声-学而思专用',
    '40482': '哪吒-细声-学而思专用',
    '40481': '摩比豆-学而思专用',
    '40480': '白雪公主-学而思专用',
    '40470': '砹客慧销',
    '40469': '喜洋洋-阴暗版',
    '40468': 'F14 青年-温柔型',
    '40245': 'F25 青年-温情范',
    '31076': '天才男童-儿童音',
    '40427': '懒洋洋-0812',
    '40246': 'F45-青年-甜美女',
    '40424': '喜洋洋',
    '40422': '懒洋洋-兴奋',
    '40421': '懒洋洋-正常',
    '40420': 'xiaoting',
    '40418': '兔子警官',
    '7002': '京小朵',
    '40212': '活泼少女',
    '40210': '元气少女',
    '40309': '俏皮甜美女生',
    '31049': 'DB-joydog-happy',
    '40229': 'F06-少年-萝莉音',
    '40366': '爽朗男大',
    '40198': '清澈少年',
    '31042': 'DB-joydog-neutral',
    '30067': '精品音色-自然童声-十八',
    '40409': 'F19-少女-淘气型',
    '40407': '上影哪吒-自然版',
    '40027': '自然童声-十八',
    '40094': '萌宠音-富贵',
    '40030': '萌音女童-花花酱',
    '40033': '清脆童声-奶芙',
    '40408': '上影哪吒-情感丰沛版',
    '40252': '纯真少女-TTT',
    '40351': '可爱童声-TTT',
    '40280': '儒雅上司',
    '40283': '美声-男声',
    '40230': 'F08 少年-淘气型',
    '40001': '自然对话风格F12',
    '40318': '撒贝宁',
    '40169': '中年磁性男',
    '40186': '男童声',
    '40231': 'F14-少年-萝莉可爱型',
    '40228': '小犀',
    '40200': '男性青年',
    '40573': '原神可莉',
    '40574': '懒洋洋',
    '40575': '洛天依',
    '40576': '冰雪奇缘-娜娜',
    '40579': '王建华老师',
    '40594': '赛赛猫3',
    '40596': '哪吒修复版',
    '32052': '04-podcast-nan',
    '32053': '04-podcast-nv',
    '32075': 'F09-Merge-Happy-ZH-EN-EMO',
    '40614': '京造球球',
    '40615': '卢卡',
    '40622': '绒创音色复刻',
    '40258': '娇羞女友',
    '32086': '摩比-中英文音色',
    '40578': '傲娇女声',
    '40577': '天才儿童',
    '40665': 'F08 少年-淘气型-英文美式发音优化版',
    '40666': '奶凶男童声',
    '40664': '定制-丧气牛马',
    '40673': '床垫-女声-年轻',
    '40674': 'BABYGO',
    '32094': 'liangyucheng-rmsil',
    '40678': 'qsnd_english_teacher',
    '40680': 'saisaimao_english_teacher',
    '40691': '毛哥',
    '40682': 'xiaohaigui',
    '40683': 'xiaohuli',
    '40684': 'xiaotiane',
    '32105': 'shulan',
    '40686': 'xiaozhangyu',
    '32110': 'xiongmao',
    '32099': 'huahuajiang_prompt',
    '40693': '定制-福尔摩斯',
    '32103': '上影哪吒-自然版-英式英语',
    '32100': '球球英文',
    '32095': '爽朗男大-VC东东英语',
    '40726': 'WAlulu',
    '40730': 'hls',
    '40775': '宇树R1',
    '40779': 'TCL复刻音色2.0',
    '40795': '上美影孙悟空私',
    '40796': '上美影黑猫警长私',
    '40801': 'TCL复刻音色3.0',
    '40807': 'TCL复刻音色4.0',
    '40808': 'zdeer女声',
    '40809': 'zdeer男声',
    '32102': '32102',
    '32097': 'F08-少年-淘气型',
    '32116': '京造娃娃-录制',
    '40810': '西高地小狗',
    '32104': 'xiaoxi_prompt',
    '40815': '云朵兔测试',
    '40819': '贝乐虎-原声',
}

# 情绪 (官方 TTS 工具 emo 参数): 0=中立 1=高兴 2=恐惧 3=悲伤 4=愤怒 5=厌恶 6=惊讶
EMOTIONS = {"0": "中立", "1": "高兴", "2": "恐惧", "3": "悲伤",
            "4": "愤怒", "5": "厌恶", "6": "惊讶"}
PITCH_RANGE = [str(i) for i in range(-5, 6)]


def _voice_label(voice_id, voice_name):
    """"小犀 (40228)" 格式。"""
    if voice_name:
        return "%s (%s)" % (voice_name, voice_id)
    return voice_id


class TtsPlayer:
    """流式 TTS mp3 收集 + PC 喇叭播放 (pygame)。无 pygame 时静默降级。"""

    def __init__(self):
        self._pygame = None
        self._enabled = False
        self._error = ""
        self._buf = bytearray()
        self._tmp = None
        self._started = False          # 本轮是否已开始播放 (防 EOF 重启重复)
        self._tts_played = False       # 本轮 TTS 是否触发过播放 (书播放被顶替的判别)
        try:
            import pygame
            pygame.mixer.init()
            self._pygame = pygame
            self._enabled = True
        except Exception as e:
            self._error = str(e)

    def begin(self):
        """新一轮 TTS 开始: 清空收集缓冲与临时文件。
        若旧文件被播放器占用 (Windows), 换新文件名, 绝不复用旧内容。
        注意: 不主动 stop() 播放 —— 有声书在播时发文字不能停书
        (暂停由云端 AUDIO_BOOK_STOP 控制); TTS 在播时由新 TTS 帧 load 自然顶替。"""
        self._buf = bytearray()
        self._started = False
        if self._enabled:
            self._tmp = os.path.join(tempfile.gettempdir(), "joyinside_tts_tmp.mp3")
            try:
                with open(self._tmp, "wb"):
                    pass
            except OSError:
                # 旧文件句柄未释放: 换时间戳文件名, 避免旧内容混入本轮
                self._tmp = os.path.join(
                    tempfile.gettempdir(),
                    "joyinside_tts_%d.mp3" % int(time.time() * 1000))
                try:
                    with open(self._tmp, "wb"):
                        pass
                except Exception:
                    pass

    def feed(self, data):
        """BINARY 帧 -> 追加写本轮 mp3 文件; 缓冲达到阈值才开始播放。
        播放开始后绝不重启 (SDL 读到 EOF 提前停也不重启, 避免开头重复);
        短回复由 TTS_COMPLETE/COMPLETE 的 play() 兜底。"""
        if not self._enabled:
            return
        if self._tmp is None:
            self.begin()
        self._buf += data
        try:
            with open(self._tmp, "ab") as f:
                f.write(data)
        except Exception:
            pass
        if not self._started and len(self._buf) >= TTS_START_THRESHOLD:
            try:
                self._pygame.mixer.music.load(self._tmp)
                self._pygame.mixer.music.play()
                self._started = True
                self._tts_played = True
            except Exception:
                pass

    def play(self):
        """TTS_COMPLETE/COMPLETE 兜底: 已在播则跳过; 未播过且有数据则播;
        播过但 EOF 提前停 (接收慢于播放) 不重启, 避免重复开头。"""
        if not self._enabled or self._tmp is None:
            return False
        try:
            if self._pygame.mixer.music.get_busy():
                return True
            if self._started or not self._buf:
                return False
            self._pygame.mixer.music.load(self._tmp)
            self._pygame.mixer.music.play()
            self._started = True
            self._tts_played = True
            return True
        except Exception as e:
            self._error = "play: %s" % e
            return False

    def stop(self):
        if self._enabled:
            try:
                self._pygame.mixer.music.stop()
            except Exception:
                pass

    @property
    def available(self):
        return self._enabled

    @property
    def error(self):
        return self._error

    def buffered_kb(self):
        """本轮已收集的音频大小 (KB), 用于日志诊断。"""
        return len(self._buf) // 1024

    def tts_was_playing(self):
        """本轮 TTS 是否触发过播放 (书播放被 TTS 顶替的判别)。"""
        return self._tts_played

    def reset_tts_flag(self):
        self._tts_played = False


# 凭据字段 (key, 显示名)
JOYINSIDE_FIELDS = [
    ("accessKeyID", "accessKeyID"),
    ("accessKeySecret", "accessKeySecret"),
    ("appId", "appId"),
    ("vendorId", "vendorId"),
    ("sn", "sn (设备SN/MAC)"),
    ("botId", "botId (自动填)"),
    ("deviceToken", "deviceToken (纯JOYINSIDE无来源,留空)"),
]


class _SurfaceScroll(ScrollFrame):
    """控制区滚动容器：底色用页面底色而不是卡片色，里面的卡片才浮得出来。

    ScrollFrame 默认把容器、画布与内容区都刷成卡片色；控制区里放的是卡片，
    同色会糊成一片，所以这里换成页面底色。另外把内容区拉到不小于可视高度，
    窗口变高时卡片能吃掉多出来的空间，不会在下面留一块空档。
    """

    def __init__(self, parent):
        """创建容器并把底色切到页面底色。

        参数：
            parent: 父容器。
        返回：
            无返回值。
        """
        super().__init__(parent)
        self.on_theme()

    def on_theme(self):
        """把容器、画布与内容区刷成页面底色。

        返回：
            无返回值。内部控件名用 getattr 取，取不到时只刷外层容器。
        """
        theme.paint(self, bg="bg")
        for name in ("_canvas", "body"):
            widget = getattr(self, name, None)
            if widget is not None:
                theme.paint(widget, bg="bg")

    def _on_canvas_configure(self, event):
        """画布尺寸变化后把内容区拉满可视高度。

        参数：
            event: Configure 事件，提供新尺寸。
        返回：
            无返回值。
        """
        super()._on_canvas_configure(event)
        self._stretch_body()

    def _on_body_configure(self, event):
        """内容区尺寸变化后按新内容高度重新拉伸。

        参数：
            event: Configure 事件，提供新尺寸。
        返回：
            无返回值。折叠/展开凭据区会让内容高度变化，拉伸要跟着重算。
        """
        super()._on_body_configure(event)
        self._stretch_body()

    def refresh_size(self):
        """按当前内容重算内容区高度（折叠、展开等改变内容高度后调用）。

        返回：
            无返回值。先跑一遍空闲任务再量：pack 之后内容区的请求尺寸要等几何计算完
            才更新，否则量到的还是折叠前的旧高度。
        """
        self.update_idletasks()
        self._stretch_body()

    def _stretch_body(self):
        """把内容区高度撑到不小于可视高度。

        返回：
            无返回值。内容比可视区高时保持内容高度（照常滚动）；
            内容更矮时把内容区拉到可视高度，给卡片留出伸展空间。
        """
        canvas = getattr(self, "_canvas", None)
        window = getattr(self, "_window", None)
        body = getattr(self, "body", None)
        if canvas is None or window is None or body is None:
            return
        try:
            canvas.itemconfigure(window, height=max(body.winfo_reqheight(),
                                                    canvas.winfo_height()))
        except tk.TclError:
            pass


class CloudPage(tk.Frame):
    def __init__(self, app, parent=None, **kw):
        super().__init__(parent, **kw)
        self.app = app
        self.root = app
        self.cfg = cfg_mod.load()
        self.event_q = queue.Queue()
        self.joy = None
        self.joy_connected = False
        self.chat_ready = False        # 收到 SERVER_VOICE_CHAT_UPDATED 才 True
        self._connecting = False        # 一键连接流程进行中 (防重入)
        self._last_conn_key = None      # 上次成功连接的凭证指纹 (AK/appId/vendorId/sn)
        self._reply_inflight = False    # 有在途 TTS 回复 (打断提示用)
        self._last_ai_text = ""         # AI 文本去重: AGENT 与 TTS_SENTENCE_START 同文只显一次
        self._book = None               # 当前有声书参数 {bookId, chapterId, url, includeTTS, started}
        self._book_pinging = False      # 播书 keepalive 循环开关
        # TTS 合成状态机
        self._synth_active = False      # 合成模式中 (BINARY 帧写入文件而非播放)
        self._synth_queue = []          # 批量队列
        self._synth_buf = bytearray()   # 当前条音频
        self._synth_text = ""           # 当前条文本，用作输出文件名
        self._synth_seq = 0             # 当前条序号
        self._synth_completed = False   # 当前条是否已收尾
        self._synth_last_ts = 0.0       # 最近一帧时间 (超时兜底)
        self._last_synth_path = ""      # 试听用
        self._mp3_dir = os.path.join(cfg_mod.app_dir(), "mp3")

        self._build_ui()
        self.player = TtsPlayer()
        if not self.player.available:
            self._log("对话", "sys",
                      "TTS 播放不可用: %s (pip install pygame 后 AI 声音可播放)" % self.player.error)
        self.after(REFRESH_MS, self._pump_queue)

    # =====================================================================
    # UI
    # =====================================================================
    def _build_ui(self):
        """搭整页：底部状态条 + 可拖动的上下分栏（上控制区、下日志区）。

        返回：
            无返回值。控制区的三张卡放在滚动容器里，窗口变矮时靠滚动条看全，
            不会把控件裁掉；日志区占满下半区。
        """
        theme.paint(self, bg="bg")
        # 状态条先占住底部：后 pack 的上下分栏再吃剩余高度，窗口变矮时状态条不被挤掉。
        self.status_var = tk.StringVar(value="就绪")
        status_bar = tk.Frame(self)
        theme.paint(status_bar, bg="status_bg")
        status_bar.pack(side=tk.BOTTOM, fill=tk.X)
        self.status_pill = controls.StatusPill(status_bar, "就绪", "idle", bg="status_bg")
        self.status_pill.pack(side=tk.LEFT, padx=theme.SP_MD, pady=theme.SP_XS)

        self._page_split = Splitter(self, orient="vertical", ratio=PAGE_SPLIT_RATIO,
                                    min_first=CONTROLS_MIN_HEIGHT,
                                    min_second=LOG_MIN_HEIGHT)
        self._page_split.pack(fill=tk.BOTH, expand=True, padx=theme.SP_LG,
                              pady=(theme.SP_LG, theme.SP_SM))

        self._controls_scroll = _SurfaceScroll(self._page_split.first)
        self._controls_scroll.pack(fill=tk.BOTH, expand=True)
        body = self._controls_scroll.body
        self._build_credential_area(body)
        self._build_chat_area(body)
        self._build_synth_area(body)

        self._build_log_area(self._page_split.second)
        # 挂在分栏上：分栏拿到真实高度后才量得准内容需求，早于此的 Configure 不算数。
        self._page_split.bind("<Configure>", self._on_split_configure, add="+")

    def _on_split_configure(self, event):
        """按控制区内容需求给上下分栏定比例。

        参数：
            event: 分栏的 Configure 事件；只处理分栏自己，子控件的冒泡事件忽略。
        返回：
            无返回值。比例 = 内容需求 / 可用高度（夹在 0.50~0.78），窗口缩放后重算，
            这样「启动最大化 → 还原成 1180×740」时合成按钮仍默认可见；用户手动拖过
            分隔条之后 Splitter 会锁住他的手感，set_ratio 不再改动（force=False）。

        @note 固定 0.58 在 150% DPI 下不够用：控制区内容请求高 591，0.58 只分到 378~529，
              TTS 的合成按钮会落到折叠线以下。按内容需求换算后，1180×740 分到 509、
              1600×1000 分到 591（正好放得下、日志区仍占满剩余高度）。
        """
        if event.widget is not self._page_split:
            return
        total = self._page_split.winfo_height()
        # 业务条件：还没排好版（高度小于两栏最小需求之和）时不算，等分栏拿到真实高度。
        if total <= CONTROLS_MIN_HEIGHT + LOG_MIN_HEIGHT + HANDLE_SIZE:
            return
        need = self._controls_scroll.body.winfo_reqheight()
        # 业务条件：内容还没量出来时不改比例，等卡片完成布局后的下一次 Configure。
        if need <= 1:
            return
        self._page_split.set_ratio(
            min(0.78, max(0.50, need / float(total - HANDLE_SIZE))))

    # ---- 凭据区 (折叠) ---------------------------------------------------
    def _build_credential_area(self, parent):
        """凭证卡：标题行放折叠开关与 botId 提示，展开后是 7 个凭据输入框与动作按钮。

        参数：
            parent: 父容器（控制区滚动容器的内容区）。
        返回：
            无返回值。输入框存在 self.joy_entries，供 _collect_creds 等读写。
        """
        card = controls.Card(parent)
        # 左右内缩与另外两张卡一致（右侧扣掉滚动条的 8 像素），三张卡左右留白对齐。
        card.pack(fill=tk.X, padx=(theme.SP_MD, theme.SP_XS), pady=(0, theme.SP_MD))
        header = tk.Frame(card)
        theme.paint(header, bg="card")
        header.pack(fill=tk.X, padx=theme.SP_MD, pady=(theme.SP_MD, theme.SP_XS))
        title = tk.Label(header, text="JOYINSIDE 凭据",
                         font=theme.ui(theme.FS_MD, bold=True), bd=0)
        theme.paint(title, bg="card", fg="text")
        title.pack(side=tk.LEFT)
        self.joy_token_var = tk.StringVar(value="botId: 未获取")
        token_label = tk.Label(header, textvariable=self.joy_token_var,
                               font=theme.ui(theme.FS_SM), bd=0)
        theme.paint(token_label, bg="card", fg="muted")
        token_label.pack(side=tk.LEFT, padx=(theme.SP_MD, 0))
        # 折叠开关：Chip 只是外观，真实状态仍由 _cred_visible 记录。
        self._cred_visible = tk.BooleanVar(value=False)
        self._cred_chip = controls.Chip(header, "显示凭据", command=self._toggle_creds)
        self._cred_chip.pack(side=tk.RIGHT)

        self.cred_frame = tk.Frame(card)
        theme.paint(self.cred_frame, bg="card")
        self.cred_frame.columnconfigure(1, weight=1)
        self.joy_entries = {}
        for row, (key, label) in enumerate(JOYINSIDE_FIELDS):
            name = tk.Label(self.cred_frame, text=label, font=theme.ui(theme.FS_SM),
                            bd=0, anchor=tk.W)
            theme.paint(name, bg="card", fg="faint")
            name.grid(row=row, column=0, sticky=tk.W, padx=(0, theme.SP_SM),
                      pady=theme.SP_XS)
            entry = controls.entry(self.cred_frame, width=36)
            entry.insert(0, str(self.cfg["joyinside"].get(key, "")))
            entry.grid(row=row, column=1, sticky="we",
                       pady=theme.SP_XS)
            self.joy_entries[key] = entry
        actions = tk.Frame(self.cred_frame)
        theme.paint(actions, bg="card")
        actions.grid(row=len(JOYINSIDE_FIELDS), column=0, columnspan=2, sticky="we",
                     pady=(theme.SP_SM, 0))
        controls.FlatButton(actions, "保存凭据", kind="subtle",
                            command=self._save_creds).pack(side=tk.LEFT)
        controls.FlatButton(actions, "重新加载", kind="subtle",
                            command=self._reload_creds).pack(side=tk.LEFT,
                                                             padx=(theme.SP_SM, 0))
        controls.FlatButton(actions, "清除 botId", kind="danger",
                            command=self._clear_botid).pack(side=tk.LEFT,
                                                            padx=(theme.SP_SM, 0))
        hint = tk.Label(actions, text="换产品时需清除旧 botId 重新获取",
                        font=theme.ui(theme.FS_XS), bd=0)
        theme.paint(hint, bg="card", fg="faint")
        hint.pack(side=tk.LEFT, padx=theme.SP_SM)

    def _toggle_creds(self):
        """折叠或展开凭据区：只做 pack/pack_forget，不销毁重建输入框。"""
        visible = not self._cred_visible.get()
        self._cred_visible.set(visible)
        self._cred_chip.set_active(visible)
        if visible:
            self.cred_frame.pack(fill=tk.X, padx=theme.SP_MD, pady=(0, theme.SP_MD))
        else:
            self.cred_frame.pack_forget()
        self._controls_scroll.refresh_size()

    def _collect_creds(self):
        for key, _ in JOYINSIDE_FIELDS:
            self.cfg["joyinside"][key] = self.joy_entries[key].get().strip()

    def _save_creds(self):
        self._collect_creds()
        try:
            cfg_mod.save(self.cfg)
            self._set_status("凭据已保存")
        except Exception as e:
            messagebox.showerror("保存失败", str(e))

    def _reload_creds(self):
        self.cfg = cfg_mod.load()
        for key, _ in JOYINSIDE_FIELDS:
            self._set_entry(self.joy_entries[key], self.cfg["joyinside"].get(key, ""))
        self._set_status("凭据已重新加载")

    def _clear_botid(self):
        """手动清除 botId: 换产品凭证后旧 botId 失效, 需重新获取。"""
        self.cfg["joyinside"]["botId"] = ""
        self._set_entry(self.joy_entries["botId"], "")
        self.joy_token_var.set("botId: 未获取")
        try:
            cfg_mod.save(self.cfg)
        except Exception:
            pass
        self._set_status("botId 已清除, 下次连接自动重新获取")

    @staticmethod
    def _set_entry(widget, value):
        widget.delete(0, tk.END)
        widget.insert(0, value)

    # ---- 文字对话框 ------------------------------------------------------
    def _build_chat_area(self, parent):
        """对话卡：连接/断开与链路状态、文本输入框、发送与打断按钮。

        参数：
            parent: 父容器（控制区滚动容器的内容区）。
        返回：
            无返回值。输入框存在 self.text_input，供 _on_send_text 读取。
        """
        card = controls.Card(parent)
        # 对话卡是控制区里唯一会伸展的块：窗口变高时多出来的高度全给它，
        # 输入框跟着变高；另外两张卡保持内容高度，不被拉成空壳。
        # 左右都留 SP_MD、右侧再扣掉滚动条的 8 像素：卡片左右到页面边缘的留白才一样宽。
        card.pack(fill=tk.BOTH, expand=True, padx=(theme.SP_MD, theme.SP_XS),
                  pady=(0, theme.SP_MD))
        header = tk.Frame(card)
        theme.paint(header, bg="card")
        header.pack(fill=tk.X, padx=theme.SP_MD, pady=(theme.SP_MD, theme.SP_XS))
        title = tk.Label(header, text="文字对话", font=theme.ui(theme.FS_MD, bold=True), bd=0)
        theme.paint(title, bg="card", fg="text")
        title.pack(side=tk.LEFT)
        note = tk.Label(header, text="回车发送，Shift+回车换行",
                        font=theme.ui(theme.FS_XS), bd=0)
        theme.paint(note, bg="card", fg="faint")
        note.pack(side=tk.RIGHT)

        # 创建顺序按视觉从上到下（连接行 -> 输入框 -> 动作行）：Tk 的 Tab 顺序就是创建顺序。
        # 连接控制行紧贴标题：链路状态用状态点表示，绿色=已连接。
        conn = tk.Frame(card)
        theme.paint(conn, bg="card")
        self.connect_btn = controls.FlatButton(conn, "连接", kind="primary",
                                               command=self._on_connect)
        self.connect_btn.pack(side=tk.LEFT)
        controls.FlatButton(conn, "断开", kind="ghost",
                            command=self._on_disconnect).pack(side=tk.LEFT,
                                                              padx=(theme.SP_SM, 0))
        # 链路状态：joy_state_var 仍是唯一状态源（_handle_event 照旧写它），
        # 状态点跟着变量走，不再单独维护一份连接状态。
        self.joy_state_var = tk.StringVar(value="🔴")
        self.joy_state_var.trace_add("write", self._on_joy_state_changed)
        self.link_pill = controls.StatusPill(conn, "未连接", "idle", bg="card")
        self.link_pill.pack(side=tk.LEFT, padx=(theme.SP_MD, 0))

        holder = tk.Frame(card)
        theme.paint(holder, bg="card")
        self.text_input = tk.Text(holder, height=3, wrap=tk.WORD, bd=0,
                                  relief=tk.FLAT, highlightthickness=1,
                                  font=theme.ui(theme.FS_BASE))
        theme.paint(self.text_input, bg="elevated", fg="text", insertbackground="text",
                    highlightbackground="border", highlightcolor="accent",
                    selectbackground="select", selectforeground="text")
        self.text_input.pack(fill=tk.BOTH, expand=True)
        # 回车发送 (Shift+回车换行)
        self.text_input.bind("<Return>", self._on_text_return)
        self.text_input.bind("<Shift-Return>", lambda e: None)
        self.text_input.bind("<MouseWheel>",
                             lambda e: self._on_text_wheel(e, self.text_input))

        # 动作行视觉上在输入框下方；pack 时先把它锚到底部，输入框才能吃掉剩余高度。
        actions = tk.Frame(card)
        theme.paint(actions, bg="card")
        controls.FlatButton(actions, "发送", kind="primary",
                            command=self._on_send_text).pack(side=tk.LEFT)
        controls.FlatButton(actions, "打断", kind="ghost",
                            command=self._on_interrupt).pack(side=tk.LEFT,
                                                             padx=(theme.SP_SM, 0))
        conn.pack(side=tk.TOP, fill=tk.X, padx=theme.SP_MD, pady=(0, theme.SP_XS))
        actions.pack(side=tk.BOTTOM, fill=tk.X, padx=theme.SP_MD,
                     pady=(theme.SP_XS, theme.SP_MD))
        holder.pack(fill=tk.BOTH, expand=True, padx=theme.SP_MD, pady=(0, theme.SP_XS))

    def _on_joy_state_changed(self, *_args):
        """链路状态变量变化时刷新状态点。

        参数：
            *_args: trace 回调带的变量名/索引等参数，未使用。
        返回：
            无返回值。joy_state_var 为 🟢 视为已连接，其余按未连接处理。
        """
        connected = self.joy_state_var.get() == "🟢"
        self.link_pill.set("已连接" if connected else "未连接",
                           "ok" if connected else "idle")

    @staticmethod
    def _on_text_wheel(event, widget):
        """文本输入框内的滚轮只滚文字自身，不带动外层控制区一起滚。

        参数：
            event: 滚轮事件，delta 为正表示向上滚。
            widget: 要滚动的文本控件。
        返回：
            "break"，阻止事件继续传给类绑定与外层窗口的滚轮绑定。
        """
        widget.yview_scroll(-1 if event.delta > 0 else 1, "units")
        return "break"

    def _on_text_return(self, event):
        # 回车发送, Shift+回车走默认换行
        if event.state & 0x1:  # Shift
            return None
        self._on_send_text()
        return "break"  # 阻止默认换行

    # ---- TTS 合成区 (请求音频合成) ---------------------------------------
    def _build_synth_area(self, parent):
        """合成卡：合成文本、音色/音量/语速/音调/情绪/采样率参数、合成与试听动作。

        参数：
            parent: 父容器（控制区滚动容器的内容区）。
        返回：
            无返回值。合成文本存在 self.synth_text，参数控件由 _synth_read_params 读取。
        """
        card = controls.Card(parent)
        # 左右内缩与对话卡一致（右侧扣掉滚动条的 8 像素），三张卡与日志卡左右留白对齐。
        card.pack(fill=tk.X, padx=(theme.SP_MD, theme.SP_XS), pady=(0, theme.SP_MD))
        header = tk.Frame(card)
        theme.paint(header, bg="card")
        header.pack(fill=tk.X, padx=theme.SP_MD, pady=(theme.SP_MD, theme.SP_XS))
        title = tk.Label(header, text="TTS 合成", font=theme.ui(theme.FS_MD, bold=True), bd=0)
        theme.paint(title, bg="card", fg="text")
        title.pack(side=tk.LEFT)
        note = tk.Label(header, text="结果保存到 mp3/ 目录",
                        font=theme.ui(theme.FS_XS), bd=0)
        theme.paint(note, bg="card", fg="faint")
        note.pack(side=tk.RIGHT)

        # 动作行紧跟标题（不贴底）：150% DPI 下控制区只分到 500 出头，合成卡内容高约 290，
        # 贴底时「合成/批量合成/试听」会落到折叠线以下；放到标题下才保证不用滚动就能点。
        actions = tk.Frame(card)
        theme.paint(actions, bg="card")
        controls.FlatButton(actions, "合成", kind="primary",
                            command=lambda: self._on_synth(False)).pack(side=tk.LEFT)
        controls.FlatButton(actions, "批量合成", kind="ghost",
                            command=lambda: self._on_synth(True)).pack(
            side=tk.LEFT, padx=(theme.SP_SM, 0))
        controls.FlatButton(actions, "试听", kind="ghost",
                            command=self._on_synth_preview).pack(
            side=tk.LEFT, padx=(theme.SP_SM, 0))
        self.synth_status_var = tk.StringVar(value="")
        synth_status = tk.Label(actions, textvariable=self.synth_status_var,
                                font=theme.ui(theme.FS_SM), bd=0, anchor=tk.W)
        # 合成进度文字是「强调色当字色」，用 accent_text：accent 在深色配色里压不住卡片底。
        theme.paint(synth_status, bg="card", fg="accent_text")
        synth_status.pack(side=tk.LEFT, fill=tk.X, expand=True, padx=(theme.SP_MD, 0))

        # 文本框视觉在动作行下面，创建顺序也放这里：Tk 的 Tab 顺序=创建顺序，才与视觉一致。
        holder = tk.Frame(card)
        theme.paint(holder, bg="card")
        self.synth_text = tk.Text(holder, height=3, wrap=tk.WORD, bd=0,
                                  relief=tk.FLAT, highlightthickness=1,
                                  font=theme.ui(theme.FS_BASE))
        theme.paint(self.synth_text, bg="elevated", fg="text", insertbackground="text",
                    highlightbackground="border", highlightcolor="accent",
                    selectbackground="select", selectforeground="text")
        self.synth_text.pack(fill=tk.BOTH, expand=True)
        self.synth_text.bind("<MouseWheel>",
                             lambda e: self._on_text_wheel(e, self.synth_text))

        # 用法说明贴在文本框下方：讲的是输入框里的写法，放在框上面会先于输入框被读到。
        hint = tk.Label(card, text="批量合成: 每行一条文本, 逐条合成保存",
                        font=theme.ui(theme.FS_XS), bd=0, anchor=tk.W)
        theme.paint(hint, bg="card", fg="faint")

        # 参数区（视觉在说明下方，创建放最后，Tab 顺序与视觉一致）。
        params = tk.Frame(card)
        theme.paint(params, bg="card")

        def param_label(text, row, column):
            """在参数表指定格子放字段名标签。

            参数：
                text: 标签文字。
                row: 所在行。
                column: 所在列。
            返回：
                无返回值。
            """
            label = tk.Label(params, text=text, font=theme.ui(theme.FS_XS), bd=0)
            theme.paint(label, bg="card", fg="faint")
            label.grid(row=row, column=column, sticky=tk.W, padx=(0, theme.SP_XS),
                       pady=(theme.SP_XS if row else 0, 0))

        # 行 0: 音色下拉 (中文名) / 音量 / 语速 / 采样率
        param_label("音色", 0, 0)
        self.synth_voice_var = tk.StringVar()
        self.synth_voice_cb = ttk.Combobox(params, textvariable=self.synth_voice_var,
                                           width=14)
        self.synth_voice_cb["values"] = tuple("%s (%s)" % (n, i) for i, n in TIMBRES.items())
        self.synth_voice_cb.set("小犀 (40228)" if "40228" in TIMBRES else "")
        self.synth_voice_cb.grid(row=0, column=1, sticky=tk.W, padx=(0, theme.SP_MD))
        param_label("音量0.5-10", 0, 2)
        self.synth_vol_entry = controls.entry(params, width=6)
        self.synth_vol_entry.insert(0, "5")
        self.synth_vol_entry.grid(row=0, column=3, sticky=tk.W, padx=(0, theme.SP_MD))
        param_label("语速0.8-1.2", 0, 4)
        self.synth_speed_entry = controls.entry(params, width=6)
        self.synth_speed_entry.insert(0, "1.0")
        self.synth_speed_entry.grid(row=0, column=5, sticky=tk.W, padx=(0, theme.SP_MD))
        param_label("采样率", 0, 6)
        self.synth_sr_var = tk.StringVar(value="16000")
        ttk.Combobox(params, textvariable=self.synth_sr_var,
                     values=("8000", "16000", "24000", "32000"),
                     width=7).grid(row=0, column=7, sticky=tk.W)

        # 行 1: 音调 (-5~5) / 情绪 (0-6) / 引擎参数说明
        param_label("音调-5~5", 1, 0)
        self.synth_pitch_var = tk.StringVar(value="0")
        ttk.Combobox(params, textvariable=self.synth_pitch_var, values=tuple(PITCH_RANGE),
                     width=7).grid(row=1, column=1, sticky=tk.W, padx=(0, theme.SP_MD),
                                   pady=(theme.SP_XS, 0))
        param_label("情绪", 1, 2)
        self.synth_emo_var = tk.StringVar(value="0")
        ttk.Combobox(params, textvariable=self.synth_emo_var,
                     values=tuple("%s (%s)" % (n, i) for i, n in EMOTIONS.items()),
                     width=12).grid(row=1, column=3, sticky=tk.W, padx=(0, theme.SP_MD),
                                    pady=(theme.SP_XS, 0))
        engine_note = tk.Label(params, text="(音调/情绪为官方引擎参数, WS 协议未公开, 可能不生效)",
                               font=theme.ui(theme.FS_XS), bd=0, anchor=tk.W)
        theme.paint(engine_note, bg="card", fg="faint")
        engine_note.grid(row=1, column=4, columnspan=4, sticky=tk.W, pady=(theme.SP_XS, 0))

        # 打包顺序按视觉从上到下：标题 -> 动作行 -> 文本框 -> 说明 -> 参数（参数贴底）。
        actions.pack(side=tk.TOP, fill=tk.X, padx=theme.SP_MD, pady=(0, theme.SP_XS))
        holder.pack(fill=tk.BOTH, expand=True, padx=theme.SP_MD, pady=(0, theme.SP_XS))
        hint.pack(side=tk.TOP, fill=tk.X, padx=theme.SP_MD)
        params.pack(side=tk.BOTTOM, fill=tk.X, padx=theme.SP_MD, pady=(0, theme.SP_XS))

    def _synth_read_params(self):
        import re as _re
        # 音色: 从 "小犀 (40228)" 提取 ID; 纯数字则直接使用
        voice_val = self.synth_voice_var.get().strip()
        m = _re.search(r"\((\d+)\)", voice_val)
        voice_id = m.group(1) if m else voice_val or "40228"
        # 情绪: 从 "高兴 (1)" 提取数字
        emo_val = self.synth_emo_var.get().strip()
        m2 = _re.search(r"\((\d)\)", emo_val)
        emotion = m2.group(1) if m2 else (emo_val if emo_val.isdigit() else "0")
        return {
            "voice_id": voice_id,
            "volume": self.synth_vol_entry.get().strip() or "5",
            "pitch": self.synth_pitch_var.get().strip() or "0",
            "speed": self.synth_speed_entry.get().strip() or "1.0",
            "emotion": emotion,
            "sample_rate": self.synth_sr_var.get(),
        }

    def _on_synth(self, batch):
        if self._synth_active:
            messagebox.showinfo("提示", "合成进行中, 请等待完成")
            return
        if not self._require_connected():
            return
        text = self.synth_text.get("1.0", tk.END).strip()
        if not text:
            messagebox.showinfo("提示", "请输入要合成的文本")
            return
        if batch:
            lines = [l.strip() for l in text.splitlines() if l.strip()]
            if not lines:
                messagebox.showinfo("提示", "批量合成: 每行一条文本")
                return
            self._synth_queue = list(lines)
            self._log("对话", "sys", "批量合成 %d 条 ..." % len(lines))
        else:
            self._synth_queue = [text.replace("\n", "，")]
        self._synth_seq = 0
        self._synth_next()

    def _synth_next(self):
        if not self._synth_queue:
            self._synth_active = False
            self.synth_status_var.set("完成")
            self._log("对话", "sys", "合成完成, 文件目录: %s" % self._mp3_dir)
            return
        text = self._synth_queue.pop(0)
        self._synth_text = text
        self._synth_seq += 1
        self._synth_active = True
        self._synth_completed = False
        self._synth_buf = bytearray()
        self._synth_last_ts = time.time()
        p = self._synth_read_params()
        # 1) 更新会话配置: 音色/音量/语速/采样率 (文档: 更新语音对话配置)
        self.joy.update_voice_config(sample_rate=p["sample_rate"],
                                     voice_speed=p["speed"],
                                     voice_volume=p["volume"],
                                     voice_id=p["voice_id"])
        # 2) 请求音频合成 (pitch/emotion 为扩展字段, 服务端可能忽略)
        self.joy.send_tts_synthesis(text, pitch=p["pitch"] or None,
                                    emotion=p["emotion"] or None)
        self._log("对话", "sys", "合成[%d]: %s" % (self._synth_seq, text[:24]))
        self.synth_status_var.set("合成中 %d: %s ..." % (self._synth_seq, text[:18]))

    def _synth_finish_current(self):
        """当前条收尾: 保存 mp3 -> 下一条。TTS_COMPLETE/超时都会调用。"""
        if not self._synth_active or self._synth_completed:
            return
        self._synth_completed = True
        if not self._synth_buf:
            self._log("对话", "sys", "合成[%d] 无音频返回 (检查参数/服务端)" % self._synth_seq)
            self._synth_next()
            return
        try:
            os.makedirs(self._mp3_dir, exist_ok=True)
        except Exception:
            pass
        path = _synth_output_path(self._mp3_dir, self._synth_text)
        name = os.path.basename(path)
        try:
            with open(path, "wb") as f:
                f.write(bytes(self._synth_buf))
        except Exception as e:
            self._log("对话", "sys", "保存失败: %s" % e)
            self._synth_next()
            return
        self._last_synth_path = path
        self._log("对话", "sys", "合成[%d] 已保存: %s (%d KB)"
                  % (self._synth_seq, path, len(self._synth_buf) // 1024))
        self.synth_status_var.set("已保存: %s" % name)
        self._synth_next()

    def _on_synth_preview(self):
        if not self._last_synth_path or not os.path.exists(self._last_synth_path):
            messagebox.showinfo("提示", "还没有合成结果, 先点「合成」")
            return
        try:
            pg = self.player._pygame
            if not pg:
                messagebox.showinfo("提示", "pygame 不可用, 无法试听")
                return
            pg.mixer.music.load(self._last_synth_path)
            pg.mixer.music.play()
            self._log("对话", "sys", "试听: %s" % self._last_synth_path)
        except Exception as e:
            self._log("对话", "sys", "试听失败: %s" % e)

    # ---- 日志区 ----------------------------------------------------------
    def _build_log_area(self, parent):
        """日志卡：对话与原始帧两块日志用标签切换，占满下半区高度。

        参数：
            parent: 父容器（上下分栏的下半区）。
        返回：
            无返回值。日志文本框存在 self.log_tabs，_log/_log_frame 照旧往里写。

        @note 分页标签用 Chip 自绘，不用 ttk.Notebook：clam 主题给页签画一圈亮色斜面，
              而它的 lightcolor 用 style.configure/style.map/theme_settings 都改不动
              （实测三者都无效，style.lookup 恒返回 clam 默认 #cfcdc8），深色底上就是
              一圈白框；顺带也让这里和全站圆角标签风格一致。
        """
        card = controls.Card(parent)
        card.pack(fill=tk.BOTH, expand=True)
        header = tk.Frame(card)
        theme.paint(header, bg="card")
        header.pack(fill=tk.X, padx=theme.SP_MD, pady=(theme.SP_SM, theme.SP_XS))
        title = tk.Label(header, text="日志", font=theme.ui(theme.FS_MD, bold=True), bd=0)
        theme.paint(title, bg="card", fg="text")
        title.pack(side=tk.LEFT)
        note = tk.Label(header, text="对话=收发摘要，原始帧=报文原文",
                        font=theme.ui(theme.FS_XS), bd=0)
        theme.paint(note, bg="card", fg="faint")
        note.pack(side=tk.RIGHT)

        # 分页标签条
        self._log_tab_bar = tk.Frame(card)
        theme.paint(self._log_tab_bar, bg="card")
        self._log_tab_bar.pack(fill=tk.X, padx=theme.SP_MD, pady=(0, theme.SP_XS))
        self._log_tab_chips = {}
        for name in ("对话", "原始帧"):
            chip = controls.Chip(self._log_tab_bar, name,
                                 command=lambda item=name: self._show_log_tab(item))
            chip.pack(side=tk.LEFT, padx=(0, theme.SP_XS))
            self._log_tab_chips[name] = chip

        # 内容区：两页叠在同一容器里，切换时 pack/pack_forget，不重建控件。
        self._log_pages = tk.Frame(card)
        theme.paint(self._log_pages, bg="card")
        self._log_pages.pack(fill=tk.BOTH, expand=True, padx=theme.SP_MD,
                             pady=(0, theme.SP_SM))
        self._log_tab_frames = {}
        self.log_tabs = {}
        self._log_empty_hints = {}      # 分页名 -> 空状态提示标签（首次写入日志后隐藏）
        for name in ("对话", "原始帧"):
            page = tk.Frame(self._log_pages)
            theme.paint(page, bg="card")
            txt = tk.Text(page, wrap=tk.WORD, state=tk.DISABLED, bd=0,
                          relief=tk.FLAT, highlightthickness=0,
                          font=theme.mono(theme.FS_BASE),
                          padx=theme.SP_SM, pady=theme.SP_XS)
            theme.paint(txt, bg="card", fg="text", insertbackground="text",
                        selectbackground="select", selectforeground="text",
                        highlightbackground="card")
            bar = SlimScrollbar(page, width=8,
                                command=lambda action, *args, view=txt: view.yview(*args)
                                if action == "moveto" else None)
            txt.configure(yscrollcommand=bar.set)
            bar.pack(side=tk.RIGHT, fill=tk.Y)
            txt.pack(side=tk.LEFT, fill=tk.BOTH, expand=True)
            self._log_tab_frames[name] = page
            self.log_tabs[name] = txt
            # 空状态提示浮在文本框左上角（place 不参与布局，日志框尺寸不受影响），
            # 首次写入日志时由 _log/_log_frame 摘掉，不重建控件。
            hint = tk.Label(page, text="未连接 · 连接后在这里显示收发记录" if name == "对话"
                            else "还没有收发报文", bd=0, anchor=tk.W,
                            font=theme.ui(theme.FS_SM))
            theme.paint(hint, bg="card", fg="faint")
            hint.place(x=theme.SP_MD, y=theme.SP_SM)
            self._log_empty_hints[name] = hint
        self._show_log_tab("对话")
        self._refresh_log_tags()

    def _show_log_tab(self, name):
        """切换日志页：显示目标页、收起另一页，并同步标签的选中态。

        参数：
            name: 分页名，取值「对话」或「原始帧」。
        返回：
            无返回值。两页控件常驻，只做 pack/pack_forget。
        """
        if name not in self.log_tabs:
            return
        self._current_log_tab = name
        for key, frame in self._log_tab_frames.items():
            if key == name:
                frame.pack(fill=tk.BOTH, expand=True)
            else:
                frame.pack_forget()
        for key, chip in self._log_tab_chips.items():
            chip.set_active(key == name)

    def _refresh_log_tags(self):
        """刷新对话日志里「我/AI/系统」三类文字色。

        返回：
            无返回值。Text 的 tag 颜色不是控件选项，换配色时只能在这里重设一遍。
        """
        txt = self.log_tabs.get("对话")
        if txt is None:
            return
        txt.tag_configure("me", foreground=theme.get("info"))
        txt.tag_configure("ai", foreground=theme.get("ok"))
        txt.tag_configure("sys", foreground=theme.get("muted"))

    def _clear_empty_hint(self, tab):
        """某个日志分页第一次写入内容时摘掉它的空状态提示。

        参数：
            tab: 日志分页名，取值「对话」或「原始帧」。
        返回：
            无返回值。摘过就把它从表里删除，后续写入不再做无用查找。
        """
        hint = self._log_empty_hints.pop(tab, None)
        if hint is not None:
            hint.place_forget()

    # =====================================================================
    # 一键连接
    # =====================================================================
    def _on_connect(self):
        if self._connecting:
            return
        if self.joy and self.joy.connected:
            return
        self._collect_creds()
        if not self.cfg["joyinside"].get("sn"):
            messagebox.showwarning("提示", "请先填 sn (在「显示凭据」里填设备 SN/MAC)")
            return
        self._connecting = True
        self.connect_btn.set_enabled(False)
        self._set_status("连接中 ...")

        def worker():
            try:
                joy = self._ensure_joy_client()
                # 凭证指纹: AK/appId/vendorId/sn 任一变更 -> 旧 botId 大概率失效, 清除重取
                key = (self.cfg["joyinside"].get("accessKeyID"),
                       self.cfg["joyinside"].get("appId"),
                       self.cfg["joyinside"].get("vendorId"),
                       self.cfg["joyinside"].get("sn"))
                if self._last_conn_key is not None and self._last_conn_key != key:
                    self._log("对话", "sys", "检测到凭证变更, 清除旧 botId 重新获取 ...")
                    self.cfg["joyinside"]["botId"] = ""
                    self.event_q.put({"type": "token_clear"})
                self._last_conn_key = key
                # 没 botId 先 getToken (一次点击完成: fetch_token 直接写回 cfg)
                if not self.cfg["joyinside"].get("botId"):
                    self._log("对话", "sys", "无 botId, 先获取 Token ...")
                    _, bot_id = joy.fetch_token()
                    self.cfg["joyinside"]["botId"] = bot_id
                joy.connect()
                self._set_status("WSS 连接中, 等待会话就绪 ...", "busy")
            except Exception as e:
                self.event_q.put({"type": "log", "level": "E",
                                  "msg": "连接失败: %s" % e})
                self.event_q.put({"type": "connect_done"})
        threading.Thread(target=worker, daemon=True).start()

    def _on_disconnect(self):
        if self.joy:
            self.joy.disconnect()
        self.joy = None          # 丢弃旧 client: 下次连接全新对象, 不受旧线程状态干扰
        self.chat_ready = False
        self.player.stop()
        self.connect_btn.set_enabled(True)
        self.connect_btn.set_text("连接")
        self._set_status("已断开", "idle")

    def _ensure_joy_client(self):
        self._collect_creds()
        if self.joy is None:
            # 客户端模块会连着 requests / websocket-client 一起导入（本机约 200ms），
            # 只在真正要连云时才导入，不拖慢工具启动。
            from joyinside.joyinside_client import JoyinsideClient
            # 直接引用 cfg 的同一 dict: fetch_token 写入的 botId 必须对 GUI 立即可见
            self.joy = JoyinsideClient(self.cfg["joyinside"], self.event_q.put)
        else:
            self.joy.creds = self.cfg["joyinside"]
        return self.joy

    # =====================================================================
    # 文字对话动作
    # =====================================================================
    def _on_send_text(self):
        if not self._require_connected():
            return
        text = self.text_input.get("1.0", tk.END).strip()
        if not text:
            return
        # 对齐固件 ai_dialogue.c:139 —— 发文字前先打断在途回复
        self.joy.send_interrupt()
        # 对齐设备行为: 每次唤醒/新一轮对话都重新 CLIENT_VOICE_CHAT_UPDATE
        # (设备日志 ai_outbound: Session begin 每次唤醒出现; 服务端可能要求新轮次重新建会话)
        self.joy.session_begin()
        self.joy.send_text_chat(text)   # TEXT 对话: AI 会真正回复 (不是 TTS 朗读)
        self.text_input.delete("1.0", tk.END)
        self._reply_inflight = False
        self.player.begin()          # 新一轮 TTS 收集
        self._log("对话", "me", "[TX] 我: %s" % text)
        self._set_status("已发送, 等待 AI 回复 ...", "busy")

    def _on_interrupt(self):
        if not self._require_connected():
            return
        self.joy.send_interrupt()
        self.player.stop()           # 停掉正在播放的 TTS
        self._reply_inflight = False
        self._log("对话", "sys", "-- 已打断 --")
        self._set_status("已打断", "idle")

    def _require_connected(self):
        if not (self.joy and self.joy.connected):
            messagebox.showwarning("提示", "未连接, 请先点「连接」")
            return False
        return True

    # =====================================================================
    # 事件队列轮询
    # =====================================================================
    def _pump_queue(self):
        """事件泵: 单个事件异常不得杀死泵 (否则后续帧/状态全无反应)。"""
        try:
            while True:
                evt = self.event_q.get_nowait()
                try:
                    self._handle_event(evt)
                except Exception as e:
                    import traceback
                    traceback.print_exc()
                    self._log("原始帧", "E", "事件处理异常: %s" % e)
        except queue.Empty:
            pass
        # 合成超时兜底: 5s 无音频帧则结束本条 (服务端异常时防卡死)
        if self._synth_active and time.time() - self._synth_last_ts > 5:
            self._log("对话", "sys", "合成[%d] 超时(5s 无音频), 结束本条" % self._synth_seq)
            self._synth_finish_current()
        # 业务条件：连着云 / 正在连接 / 正在合成 / 正在播书 / 这一拍刚处理过事件时
        # 保持 50ms 高频；其余时间页面只是挂着，降到 5Hz，少叫醒主线程。
        busy = (self.joy_connected or self._connecting or self._synth_active
                or self._book_pinging or not self.event_q.empty())
        self.after(REFRESH_MS if busy else IDLE_REFRESH_MS, self._pump_queue)

    def _handle_event(self, evt):
        t = evt.get("type")
        if t == "log":
            # client 日志 -> 原始帧 Tab (调试细节)
            self._log("原始帧", evt.get("level", "I"), evt.get("msg", ""))
        elif t == "state":
            self.joy_connected = evt.get("connected", False)
            self.joy_state_var.set("🟢" if self.joy_connected else "🔴")
            if self.joy_connected:
                self.connect_btn.set_enabled(False)
                self.connect_btn.set_text("已连接")
                self._set_status("🟢 已连接 JOYINSIDE, 等待会话就绪 ...", "ok")
                self._log("对话", "sys", "JOYINSIDE 已连接")
            else:
                self.chat_ready = False
                self.connect_btn.set_enabled(True)
                self.connect_btn.set_text("连接")
                self._set_status("已断开", "idle")
            self._log("原始帧", "I", "state: connected=%s" % self.joy_connected)
        elif t == "token_clear":
            # 凭证变更: 清 UI 里的旧 botId (cfg 已在 worker 线程清除)
            self._set_entry(self.joy_entries["botId"], "")
            self.joy_token_var.set("botId: 未获取")
            try:
                cfg_mod.save(self.cfg)
            except Exception:
                pass
        elif t == "token":
            bot_id = evt.get("botId", "")
            # 合法性校验: 真实 botId 为 32 位 hex。异常值 (如测试脚本的占位符)
            # 只显示不落盘, 避免污染 credentials.json 导致下次连不上。
            valid = isinstance(bot_id, str) and len(bot_id) == 32 and all(c in "0123456789abcdef" for c in bot_id)
            if valid:
                self.cfg["joyinside"]["botId"] = bot_id
                self._set_entry(self.joy_entries["botId"], bot_id)
                self.joy_token_var.set("botId: %s" % bot_id)
                try:
                    cfg_mod.save(self.cfg)
                except Exception:
                    pass
            else:
                self._log("对话", "sys", "botId 异常 (%r), 不保存" % bot_id)
            self._log("对话", "sys", "获取 botId 成功: %s" % bot_id)
        elif t == "connect_done":
            self._connecting = False
            self.connect_btn.set_enabled(True)
        elif t == "frame":
            self._on_frame(evt)

    def _on_frame(self, evt):
        """上下行帧: 原始帧 Tab 全量; 对话 Tab 提取关键字段 (对齐固件 ai_session.c 事件表)。"""
        self._log_frame(evt)
        if evt.get("dir") != "rx":
            return
        if evt.get("contentType") == "BINARY":
            # 流式 TTS mp3: 合成模式下写入文件, 否则收集播放
            data = evt.get("data")
            if not isinstance(data, (bytes, bytearray)):
                return
            if self._synth_active:
                self._synth_buf += bytes(data)
                self._synth_last_ts = time.time()
            else:
                self.player.feed(bytes(data))
            return
        try:
            root = json.loads(evt.get("raw", "{}"))
        except Exception:
            return
        ct = root.get("contentType", "")
        content = root.get("content", {})
        et = content.get("eventType", "") if isinstance(content, dict) else ""
        ed = content.get("eventData", {}) if isinstance(content, dict) else {}

        if ct == "EVENT" and et == "SERVER_VOICE_CHAT_UPDATED":
            self.chat_ready = True
            self._set_status("🟢 会话就绪, 可以发文字了", "ok")
        elif ct == "EVENT" and et == "CFG_BOT_EVENT":
            # 学习服务端默认音色名 -> 加入合成音色下拉
            ed = content.get("eventData", {}) if isinstance(content, dict) else {}
            t = ed.get("timbre", {}) if isinstance(ed, dict) else {}
            vid = t.get("voiceId", "") if isinstance(t, dict) else ""
            vname = t.get("voiceName", "") if isinstance(t, dict) else ""
            if vid and vname:
                label = _voice_label(vid, vname)
                vals = list(self.synth_voice_cb["values"])
                if label not in vals:
                    vals.append(label)
                    self.synth_voice_cb["values"] = tuple(vals)
                if not self.synth_voice_var.get():
                    self.synth_voice_var.set(label)
        elif ct == "EVENT" and et == "CALL_AGENT_START_EVENT":
            self._log("对话", "sys", "AI 开始处理 ...")
        elif ct == "EVENT" and et == "TTS_SENTENCE_START":
            self._reply_inflight = True
            self._show_ai_text(ed.get("text", "") if isinstance(ed, dict) else "")
        elif ct == "EVENT" and et == "TTS_COMPLETE":
            if self._synth_active:
                self._synth_finish_current()   # 合成模式: 本条收尾
            else:
                self._reply_inflight = False
                if self.player.play():
                    self._log("对话", "sys", "(TTS 音频播放中 ... %d KB)" % self.player.buffered_kb())
                else:
                    self._log("对话", "sys", "(本轮无 TTS 音频, 跳过播放)")
                self._set_status("AI 回复播放中 ...", "ok")
                # 播书场景: 前导 TTS 已收完, 启动章节下载 (对齐固件 ai_book.c WAIT_TTS -> STREAMING)
                if self._book and not self._book.get("started"):
                    self._start_book()
        elif ct == "EVENT" and et == "COMPLETE":
            if self._synth_active:
                return  # 合成只由 TTS_COMPLETE 或超时收尾
            self._reply_inflight = False
            # 兜底: 音频晚到 (TTS_COMPLETE 时还没收完) 的情况在此补播
            if self.player.play():
                self._log("对话", "sys", "(TTS 音频播放中 ...)")
            self._set_status("🟢 会话就绪, 可以发文字了", "ok")
        elif ct == "EVENT" and et == "CALL_AGENT_INTERRUPTED":
            self._log("对话", "sys", "-- AI 回复被打断 (服务端) --")
        elif ct == "EVENT" and et == "INTERRUPT":
            # 服务端对 CLIENT_INTERRUPT 的例行回执: 仅在有在途回复时提示
            if self._reply_inflight:
                self._log("对话", "sys", "-- 打断上轮回复 --")
            self._reply_inflight = False
        elif ct == "EVENT" and et == "VOICE_CHAT_EXIT_EVENT":
            self.chat_ready = False
            self.player.stop()
            self._log("对话", "sys", "-- 对话结束 --")
            self._set_status("已连接, 会话已结束", "ok")
        elif ct == "EVENT" and et == "EMPTY_CONTENT":
            self._log("对话", "sys", "(空回复, 无内容)")
        elif ct == "EXCEPTION":
            msg = root.get("msg", "")
            self._log("对话", "sys", "服务端异常: code=%s %s" % (root.get("code"), msg))
        elif ct == "ASR":
            text = content.get("text", "") if isinstance(content, dict) else ""
            if text:
                self._log("对话", "ai", "[RX] AI(ASR): %s" % text)
        elif ct == "AGENT":
            # AGENT 帧可能带 eventType (事件) 或 content 文本; 文本与 TTS 字幕去重
            if et:
                self._log("对话", "sys", "AGENT: %s" % et)
            else:
                self._show_ai_text(content.get("content", "") if isinstance(content, dict) else "")
        elif ct == "AUDIO_BOOK":
            self._on_book_event(et, ed)

    def _show_ai_text(self, text):
        """AI 文本统一入口: AGENT 与 TTS_SENTENCE_START 同文本只显示一次。"""
        if not text:
            return
        if text != self._last_ai_text:
            self._last_ai_text = text
            self._log("对话", "ai", "[RX] AI: %s" % text)

    def _on_book_event(self, et, ed):
        """有声书下行事件 (对齐固件 ai_session.c d_book_func + ai_book.c)。"""
        if et == "AUDIO_BOOK_PLAY":
            bid = ed.get("bookId", "") if isinstance(ed, dict) else ""
            cid = ed.get("chapterId", "") if isinstance(ed, dict) else ""
            url = ed.get("audioURL", "") if isinstance(ed, dict) else ""
            inc_tts = ed.get("includeTTS", True) if isinstance(ed, dict) else True
            self._log("对话", "sys",
                      "云端下发播书: book=%s chapter=%s includeTTS=%s"
                      % (bid, cid, inc_tts))
            self._book = {"bookId": bid, "chapterId": cid, "url": url,
                          "includeTTS": inc_tts, "started": False}
            if not inc_tts:
                # 无前导 TTS: 直接开始 (固件: includeTTS=false 时不等 TTS)
                self._start_book()
        elif et == "AUDIO_BOOK_STOP":
            self._log("对话", "sys", "云端下发停止播书")
            self._stop_book()
        elif et == "AUDIO_BOOK_PANG":
            pass  # 服务端 keepalive ack, 忽略

    def _start_book(self):
        """开始播书: 上行 book_play + 后台下载章节音频 (对齐固件 ai_book.c)。"""
        b = self._book
        if not b or not b.get("url") or b.get("started"):
            return
        b["started"] = True
        self._log("对话", "sys", "开始播书: 上行 AUDIO_BOOK_PLAY, 下载章节音频 ...")
        if self.joy:
            self.joy.book_play(b["bookId"], b["chapterId"])
        threading.Thread(target=self._book_download_worker, args=(b,), daemon=True).start()

    def _book_download_worker(self, b):
        """下载 audioURL -> pygame 播放 -> 播完上行 book_stop(finish)。
        播书期间 1s 一次 AUDIO_BOOK_PING keepalive (固件 BOOK_PING_INTERVAL_MS=1000)。"""
        tmp = os.path.join(tempfile.gettempdir(), "joyinside_book_tmp.mp3")
        try:
            import requests
            with requests.get(b["url"], stream=True, timeout=30) as r:
                r.raise_for_status()
                with open(tmp, "wb") as f:
                    for chunk in r.iter_content(chunk_size=16384):
                        if chunk:
                            f.write(chunk)
            pg = self.player._pygame
            if not pg:
                self._log("对话", "sys", "pygame 不可用, 无法播放有声书")
                return
            # 等前导 TTS 播完再开始书 (固件: book_wait_inactive)
            for _ in range(150):
                if not pg.mixer.music.get_busy():
                    break
                time.sleep(0.1)
            pg.mixer.music.load(tmp)
            pg.mixer.music.play()
            self._log("对话", "sys", "🎵 有声书开始播放")
            # keepalive + 播完检测
            self._book_pinging = True
            while self._book_pinging and self.joy and self.joy.connected:
                try:
                    self.joy.book_ping()
                except Exception:
                    pass
                time.sleep(1)
                if pg.mixer.music.get_busy():
                    continue
                # 播放停止: 区分「被 TTS 顶掉 (barge-in)」与「自然播完」。
                # 书播放中 AI 回复的 TTS 会 load 顶掉书; 等 TTS 播完再从头恢复书
                # (设备是断点恢复, GUI 简化从头), 且不误报 finish 切下一集。
                if self.player.tts_was_playing():
                    self.player.reset_tts_flag()
                    for _ in range(600):
                        if not pg.mixer.music.get_busy():
                            break
                        time.sleep(0.1)
                    if self._book_pinging and self._book is b:
                        try:
                            pg.mixer.music.load(tmp)
                            pg.mixer.music.play()
                        except Exception:
                            pass
                    continue
                break
            if self.joy and self.joy.connected and self._book is b:
                # 自然播完: 上报 finish (固件 book_send_stop finish=true)
                self.joy.book_stop(b["bookId"], b["chapterId"], progress=0, finish=True)
            self._log("对话", "sys", "有声书播放结束")
        except Exception as e:
            self.event_q.put({"type": "log", "level": "E", "msg": "播书失败: %s" % e})
        finally:
            self._book_pinging = False
            if self._book is b:
                self._book = None

    def _stop_book(self):
        """停止播书: 停播放 + 上行 book_stop (对齐固件 ai_book_stop)。\n        置 self._book=None 防止下载线程误判"自然播完"补发 finish=True 切下一集。"""
        self._book_pinging = False
        try:
            if self.player._pygame:
                self.player._pygame.mixer.music.stop()
        except Exception:
            pass
        b = self._book
        self._book = None
        if b and self.joy and self.joy.connected:
            self.joy.book_stop(b["bookId"], b["chapterId"], progress=0, finish=False)
        self._log("对话", "sys", "有声书已停止")

    # =====================================================================
    # 日志
    # =====================================================================
    def _log(self, tab, level, msg):
        txt = self.log_tabs.get(tab)
        if txt is None:
            return
        self._clear_empty_hint(tab)
        ts = datetime.datetime.now().strftime("%H:%M:%S.%f")[:-3]
        tag = {"me": "me", "ai": "ai", "sys": "sys"}.get(level)
        if tag:
            txt.configure(state=tk.NORMAL)
            txt.insert(tk.END, "[%s] %s\n" % (ts, msg), tag)
        else:
            prefix = {"I": "I", "W": "W", "E": "E", "D": "D"}.get(level, "I")
            txt.configure(state=tk.NORMAL)
            txt.insert(tk.END, "[%s] %s %s\n" % (ts, prefix, msg))
        if int(txt.index("end-1c").split(".")[0]) > LOG_MAX_LINES:
            txt.delete("1.0", "%d.0" % (int(txt.index("end-1c").split(".")[0]) - MAX_VIEW_LINES))
        txt.configure(state=tk.DISABLED)
        txt.see(tk.END)

    def _log_frame(self, evt):
        txt = self.log_tabs["原始帧"]
        self._clear_empty_hint("原始帧")
        ts = datetime.datetime.now().strftime("%H:%M:%S.%f")[:-3]
        d = "↑ TX" if evt.get("dir") == "tx" else "↓ RX"
        ct = evt.get("contentType", "")
        summary = evt.get("summary", "")
        raw = evt.get("raw", "")
        line = "[%s] %s [%s] %s\n%s\n" % (ts, d, ct, summary, raw)
        txt.configure(state=tk.NORMAL)
        txt.insert(tk.END, line + "-" * 60 + "\n")
        if int(txt.index("end-1c").split(".")[0]) > LOG_MAX_LINES:
            txt.delete("1.0", "%d.0" % (int(txt.index("end-1c").split(".")[0]) - MAX_VIEW_LINES))
        txt.configure(state=tk.DISABLED)
        txt.see(tk.END)

    def _set_status(self, msg, tone=None):
        """更新底部状态条。

        参数：
            msg: 状态文字。
            tone: 语气；ok=成功、busy=进行中、err=失败，其余按空闲处理。
        返回：
            无返回值。状态点颜色按语气取，文字同步写进 status_var 供旧调用点读取。
        """
        self.status_var.set(msg)
        state = {"ok": "ok", "busy": "warn", "err": "danger"}.get(tone, "idle")
        self.status_pill.set(msg, state)

    def on_theme(self):
        """配色变化后刷新本页。

        返回：
            无返回值。先刷本页底色与日志标签色（这两样没有颜色角色机制），
            再让子控件按各自的颜色角色或 on_theme() 重染。
        """
        theme.paint(self, bg="bg")
        self._refresh_log_tags()
        for child in self.winfo_children():
            theme.retint(child)

    def apply_theme(self):
        """主题切换后刷新本页（旧接口名，main.py 调用）。

        返回：
            无返回值。retint 会先调本页 on_theme()，再递归刷新整棵控件树。
        """
        theme.retint(self)

    def shutdown(self):
        """主窗口关闭时调用: 断开连接、停播并停掉有声书下载线程。"""
        self._book_pinging = False
        if self.joy:
            try:
                self.joy.disconnect()
            except Exception:
                pass
            self.joy = None
        try:
            self.player.stop()
        except Exception:
            pass
