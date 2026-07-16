"""
JoyInside 云连接模拟器 —— GUI 主程序。

在 PC 上复刻 ESP32 连云全流程: 连接/鉴权、会话初始化、麦克风上行对话、
扬声器播放 TTS、语音或文本触发有声书、并对"播书期 WS 掉线"做实时诊断。

用途: 若 PC 上同样掉线 → 服务端/网络问题, 而非 ESP32 端问题。

运行: python app.py
依赖: pip install -r requirements.txt
"""
import json
import os
import sys
import queue
import threading
import time
import atexit
import tkinter as tk
from tkinter import ttk, scrolledtext, messagebox

import protocol
import audio_io
from cloud_client import CloudClient


def _base_dir():
    # PyInstaller 打包后 __file__ 指向临时解包目录, 会导致 config.json/log 写到临时区每次丢失。
    # 冻结态用 exe 所在目录, 使配置与日志持久化在 exe 同级。
    if getattr(sys, "frozen", False):
        return os.path.dirname(sys.executable)
    return os.path.dirname(os.path.abspath(__file__))


BASE_DIR = _base_dir()
CONFIG_PATH = os.path.join(BASE_DIR, "config.json")

CRED_FIELDS = [
    ("accessKeyId", "AccessKey ID", protocol.DEFAULT_ACCESSKEY_ID),
    ("accessKeySecret", "AccessKey Secret", ""),
    ("botId", "Bot ID", ""),
    ("did", "设备 DID", ""),
    ("deviceToken", "Device Token", ""),
]

LOG_COLORS = {"info": "#c8c8c8", "warn": "#e0b020", "err": "#ff5555",
              "rx": "#5fd7ff", "tx": "#87d787"}


class App:
    def __init__(self, root: tk.Tk):
        self.root = root
        root.title("JoyInside 云连接模拟器 (ESP32 掉线诊断)")
        root.geometry("1040x760")
        root.configure(bg="#1e1e1e")

        self.client: CloudClient | None = None
        self.player = audio_io.AudioPlayer(log=self._log_threadsafe)
        self.mic = audio_io.MicCapture(on_frame=self._on_mic_frame, log=self._log_threadsafe,
                                       on_ready=lambda: self._q.put(("mic_ready", None)))
        self.downloader = audio_io.BookDownloader(self.player, log=self._log_threadsafe,
                                                  on_finish=lambda: self._q.put(("book_finished", None)))
        self.talking = False
        self._talk_buf = bytearray()   # 按住期间的录音缓存(松开才整段上行)
        self._flush_gen = 0            # 上行整段发送的代号: 新一次按住会作废上一段未发完的发送
        self.book_active = False   # 有声书播放中: 屏蔽对话 INTERRUPT 误清 + 对话TTS二进制不混流
                                   # 注意: 跟随"播放"而非"下载"——下载~1s完但播放数十秒, 只由显式停止清除
        self._hb_cnt = {}          # 心跳累计计数(ws_ping/ws_pong/bping/bpang)

        self._q = queue.Queue()   # 后台线程 → 主线程 的 UI 更新队列
        self.vars = {}

        # 落盘日志(过夜诊断必需, 避免 GUI 文本框无限膨胀)。放到 log/ 子目录, 保持工程目录整洁。
        logdir = os.path.join(BASE_DIR, "log")
        try:
            os.makedirs(logdir, exist_ok=True)
        except Exception:
            logdir = os.path.dirname(os.path.abspath(__file__))
        logname = "cloud_sim-" + time.strftime("%Y%m%d-%H%M%S") + ".log"
        self.logpath = os.path.join(logdir, logname)
        try:
            self.logfile = open(self.logpath, "a", encoding="utf-8")
        except Exception:
            self.logfile = None
        atexit.register(self._close_logfile)   # 兜底: 即使异常退出也释放文件句柄

        self._build_ui()
        self._load_config()
        self.root.after(50, self._drain_queue)
        self.root.protocol("WM_DELETE_WINDOW", self._on_close)
        self._log("info", "音频环境: " + audio_io.audio_status())
        self._log("info", f"日志落盘: {self.logpath}")

    # ─────────────────────────── UI 构建 ───────────────────────────
    def _build_ui(self):
        style = ttk.Style()
        try:
            style.theme_use("clam")
        except Exception:
            pass

        # ===== 底部交互区(先建, 用 side=bottom 逆序压栈; 视觉自上而下: 状态→控制→凭据) =====

        # 凭据区(最底)
        cred = ttk.LabelFrame(self.root, text="云凭据 (从设备串口日志读取: 'did is: ...' 等)")
        cred.pack(side="bottom", fill="x", padx=8, pady=4)
        for i, (key, label, default) in enumerate(CRED_FIELDS):
            ttk.Label(cred, text=label).grid(row=i, column=0, sticky="e", padx=4, pady=1)
            var = tk.StringVar(value=default)
            self.vars[key] = var
            show = "" if key in ("accessKeyId", "botId", "did") else "*"
            ttk.Entry(cred, textvariable=var, width=70, show=show).grid(
                row=i, column=1, sticky="w", padx=4, pady=1)
        cred.columnconfigure(1, weight=1)
        opt = ttk.Frame(cred)
        opt.grid(row=len(CRED_FIELDS), column=0, columnspan=2, sticky="w", padx=4, pady=4)
        ttk.Label(opt, text="上行编码:").pack(side="left")
        self.vars["input_codec"] = tk.StringVar(value="pcm")
        ttk.Combobox(opt, textvariable=self.vars["input_codec"], width=6,
                     values=["pcm", "opus"], state="readonly").pack(side="left", padx=4)
        self.vars["auto_reconnect"] = tk.BooleanVar(value=True)
        ttk.Checkbutton(opt, text="自动重连", variable=self.vars["auto_reconnect"]).pack(side="left", padx=8)
        ttk.Button(opt, text="保存配置", command=self._save_config).pack(side="left", padx=4)
        self.btn_connect = ttk.Button(opt, text="连接", command=self._toggle_connect)
        self.btn_connect.pack(side="left", padx=8)

        # 控制区
        ctl = ttk.LabelFrame(self.root, text="对话 / 有声书 控制")
        ctl.pack(side="bottom", fill="x", padx=8, pady=4)
        self.btn_talk = ttk.Button(ctl, text="🎤 按住说话 (按住不放, 松开/移开即结束)",
                                   state="disabled")
        self.btn_talk.grid(row=0, column=0, padx=4, pady=4)
        # 按住说话: 按下开始, 松开/移开结束
        self.btn_talk.bind("<ButtonPress-1>", self._talk_press)
        self.btn_talk.bind("<ButtonRelease-1>", self._talk_release)
        self.btn_talk.bind("<Leave>", self._talk_leave)
        # 麦克风状态红绿灯
        self.mic_led = tk.Label(ctl, text="● MIC 未开", fg="#ff5555", bg="#2b2b2b",
                                font=("微软雅黑", 10, "bold"), padx=8)
        self.mic_led.grid(row=0, column=1, padx=4)
        ttk.Button(ctl, text="打断", command=self._interrupt).grid(row=0, column=2, padx=4)
        ttk.Button(ctl, text="停止有声书", command=self._stop_book).grid(row=0, column=3, padx=4)

        ttk.Label(ctl, text="文本输入(触发对话/有声书, 免ASR):").grid(row=1, column=0, sticky="e", padx=4)
        self.vars["text_input"] = tk.StringVar(value="播放有声书")
        e1 = ttk.Entry(ctl, textvariable=self.vars["text_input"], width=50)
        e1.grid(row=1, column=1, columnspan=2, sticky="w", padx=4, pady=2)
        e1.bind("<Return>", lambda ev: self._send_text_input())
        ttk.Button(ctl, text="发送文本", command=self._send_text_input).grid(row=1, column=3, padx=4)

        ttk.Label(ctl, text="TTS 直读:").grid(row=2, column=0, sticky="e", padx=4)
        self.vars["tts_input"] = tk.StringVar(value="你好，我是测试")
        e2 = ttk.Entry(ctl, textvariable=self.vars["tts_input"], width=50)
        e2.grid(row=2, column=1, columnspan=2, sticky="w", padx=4, pady=2)
        ttk.Button(ctl, text="发送TTS", command=self._send_tts).grid(row=2, column=3, padx=4)

        # 状态 / 统计
        st = ttk.LabelFrame(self.root, text="状态 / 统计")
        st.pack(side="bottom", fill="x", padx=8, pady=4)
        self.lbl_state = ttk.Label(st, text="未连接", font=("Consolas", 10, "bold"))
        self.lbl_state.pack(side="left", padx=8)
        self.lbl_stat = ttk.Label(st, text="", font=("Consolas", 9))
        self.lbl_stat.pack(side="left", padx=8)

        # ASR/TTS 显示
        conv = ttk.LabelFrame(self.root, text="识别(ASR) / 字幕(TTS)")
        conv.pack(side="bottom", fill="x", padx=8, pady=4)
        self.txt_conv = scrolledtext.ScrolledText(conv, height=4, bg="#111", fg="#eee",
                                                  font=("微软雅黑", 10))
        self.txt_conv.pack(fill="x")

        # ===== 顶部: 左=诊断日志(占满剩余空间)  右=实时链路状态面板 =====
        top = ttk.Frame(self.root)
        top.pack(side="top", fill="both", expand=True, padx=8, pady=4)

        # 右侧: 动态状态面板(心跳类高频事件在此原地刷新, 不刷滚动日志)
        panel = ttk.LabelFrame(top, text="实时链路状态")
        panel.pack(side="right", fill="y", padx=(6, 0))
        self.status_vars = {}
        self.status_labels = {}
        panel_rows = [
            ("ws_ping", "WS PING 发送"),
            ("ws_pong", "WS PONG 接收"),
            ("bping", "书 PING 发送"),
            ("bpang", "书 PANG 接收"),
            ("book_net", "有声书下载"),
        ]
        for i, (key, label) in enumerate(panel_rows):
            ttk.Label(panel, text=label, font=("微软雅黑", 9)).grid(
                row=i, column=0, sticky="w", padx=6, pady=3)
            var = tk.StringVar(value="—")
            self.status_vars[key] = var
            lbl = tk.Label(panel, textvariable=var, font=("Consolas", 10, "bold"),
                           fg="#888", bg="#1e1e1e", width=16, anchor="w")
            lbl.grid(row=i, column=1, sticky="w", padx=6, pady=3)
            self.status_labels[key] = lbl
        ttk.Label(panel, text="(可扩展更多状态)", font=("微软雅黑", 8),
                  foreground="#666").grid(row=len(panel_rows), column=0, columnspan=2,
                                          sticky="w", padx=6, pady=(8, 4))

        # 左侧: 诊断日志 + 工具条(暂停滚动)
        logf = ttk.LabelFrame(top, text="诊断日志 (蓝=收 绿=发 黄=警告 红=错误)")
        logf.pack(side="left", fill="both", expand=True)
        bar = ttk.Frame(logf)
        bar.pack(side="top", fill="x")
        self.vars["autoscroll"] = tk.BooleanVar(value=True)
        ttk.Checkbutton(bar, text="自动滚动", variable=self.vars["autoscroll"]).pack(side="left", padx=4)
        ttk.Button(bar, text="清空日志", command=self._clear_log).pack(side="left", padx=4)
        ttk.Button(bar, text="打开日志目录", command=self._open_logdir).pack(side="left", padx=4)
        self.txt_log = scrolledtext.ScrolledText(logf, bg="#000", fg="#ccc",
                                                 font=("Consolas", 9))
        self.txt_log.pack(fill="both", expand=True)
        for lvl, col in LOG_COLORS.items():
            self.txt_log.tag_config(lvl, foreground=col)

    def _clear_log(self):
        self.txt_log.delete("1.0", "end")

    def _open_logdir(self):
        try:
            os.startfile(os.path.dirname(self.logpath))
        except Exception as e:
            self._log("warn", f"打开日志目录失败: {e}")

    def _set_mic_led(self, state):
        # state: "off"(红/未开) | "warming"(黄/准备中) | "on"(绿/就绪录音)
        if state == "on":
            self.mic_led.config(text="● MIC 就绪录音", fg="#4caf50")
        elif state == "warming":
            self.mic_led.config(text="● MIC 准备中…", fg="#e0b020")
        else:
            self.mic_led.config(text="● MIC 未开", fg="#ff5555")


    # ─────────────────────────── 配置持久化 ───────────────────────────
    def _load_config(self):
        if not os.path.exists(CONFIG_PATH):
            return
        try:
            with open(CONFIG_PATH, "r", encoding="utf-8") as f:
                data = json.load(f)
            for k, v in data.items():
                if k in self.vars:
                    var = self.vars[k]
                    (var.set(v) if not isinstance(var, tk.BooleanVar) else var.set(bool(v)))
        except Exception as e:
            self._log("warn", f"读取配置失败: {e}")

    def _save_config(self):
        data = {}
        for k, var in self.vars.items():
            data[k] = var.get()
        try:
            with open(CONFIG_PATH, "w", encoding="utf-8") as f:
                json.dump(data, f, ensure_ascii=False, indent=2)
            self._log("info", f"配置已保存到 {CONFIG_PATH}")
        except Exception as e:
            self._log("err", f"保存配置失败: {e}")

    def _creds(self) -> dict:
        return {k: self.vars[k].get().strip() for k, _, _ in CRED_FIELDS}

    # ─────────────────────────── 连接 ───────────────────────────
    def _toggle_connect(self):
        if self.client:
            self._disconnect()
        else:
            self._connect()

    def _connect(self):
        creds = self._creds()
        missing = [lbl for k, lbl, _ in CRED_FIELDS if not creds[k]]
        if missing:
            messagebox.showwarning("缺少凭据", "请填写: " + ", ".join(missing))
            return
        self.client = CloudClient(
            creds,
            callbacks={
                "on_log": self._log_threadsafe,
                "on_state": lambda s: self._q.put(("state", s)),
                "on_asr": lambda t, f: self._q.put(("asr", (t, f))),
                "on_tts_sentence": lambda t: self._q.put(("tts", t)),
                "on_event": lambda e: self._q.put(("event", e)),
                "on_book_play": lambda info: self._q.put(("book_play", info)),
                "on_book_stop": lambda: self._q.put(("book_stop", None)),
                "on_audio": self._on_audio_frame,
                "on_disconnect": lambda r: self._q.put(("disconnect", r)),
                # 心跳类 → 状态面板(不刷滚动日志)
                "on_ws_ping": lambda _: self._q.put(("hb", ("ws_ping", 0))),
                "on_ws_pong": lambda iv: self._q.put(("hb", ("ws_pong", iv))),
                "on_bping": lambda iv: self._q.put(("hb", ("bping", iv))),
                "on_bpang": lambda iv: self._q.put(("hb", ("bpang", iv))),
            },
            input_codec=self.vars["input_codec"].get(),
            auto_reconnect=self.vars["auto_reconnect"].get(),
        )
        self.client.start()
        self.btn_connect.config(text="断开")
        self.btn_talk.config(state="normal")
        self._log("info", "已发起连接")
        self._tick_stats()

    def _disconnect(self):
        if self.talking:
            self._talk_stop()
        self.downloader.stop()
        if self.client:
            self.client.stop()
            self.client = None
        self.btn_connect.config(text="连接")
        self.btn_talk.config(state="disabled")
        self.lbl_state.config(text="未连接")
        self._set_mic_led("off")

    # ─────────────────────────── 对话控制 ───────────────────────────
    # 按住说话(push-to-talk): 鼠标左键按下→开始录音上行; 松开或移开按钮→结束并发 AUDIO_FINISH。
    # 由人手动精确控制起止, 不再靠自动判断说话结束(避免提前截断上行)。
    TALK_IDLE_TEXT = "🎤 按住说话 (按住不放, 松开/移开即结束)"
    TALK_WARM_TEXT = "🟡 麦克风准备中… (等绿灯再说)"
    TALK_ON_TEXT = "🔴 正在录音… (松开结束)"

    def _talk_press(self, event=None):
        if not self.client or self.talking:
            return
        if "disabled" in self.btn_talk.state():
            return
        self._talk_start()

    def _talk_release(self, event=None):
        if self.talking:
            self._talk_stop()

    def _talk_leave(self, event=None):
        # 按住状态下鼠标移出按钮 → 视为松开, 结束录音(按用户要求)
        if self.talking:
            self._talk_stop()

    def _talk_start(self):
        if not self.client:
            return
        # 唤醒: 停书 + 打断当前播放 + 清播放缓冲; 按住期间只缓存录音, 不上行
        self._stop_book_local()
        self.player.reset()
        self.client.send_interrupt()
        self._flush_gen += 1           # 作废上一段可能仍在发送的整段上行
        self._talk_buf = bytearray()
        if self.mic.start():
            self.talking = True
            self.btn_talk.config(text=self.TALK_WARM_TEXT)
            self._set_mic_led("warming")
        else:
            self._set_mic_led("off")   # 打开麦克风失败, 保持红灯

    def _on_mic_ready(self):
        # 麦克风预热完成(设备真正稳定出音): 只在仍按住时才转绿灯提示可以说话
        if self.talking:
            self.btn_talk.config(text=self.TALK_ON_TEXT)
            self._set_mic_led("on")

    def _talk_stop(self):
        if not self.talking:
            return
        self.mic.stop()            # 停采集并把队列剩余帧回吐(累加进 _talk_buf), 保住尾音
        self.talking = False
        self.btn_talk.config(text=self.TALK_IDLE_TEXT)
        self._set_mic_led("off")
        buf = bytes(self._talk_buf)
        self._talk_buf = bytearray()
        # 松开后才把整段录音一次性上行 + AUDIO_FINISH: 云端只在此刻处理一次, 不再边说边被 VAD 抢答
        if self.client and buf:
            gen = self._flush_gen
            threading.Thread(target=self._flush_utterance, args=(buf, gen), daemon=True).start()

    def _flush_utterance(self, buf: bytes, gen: int):
        # 松开后整段上行, 但按≈1x实时节奏分片发送: 云端是实时ASR, 瞬间灌完整段会撑爆其
        # 接收/解码缓冲导致后半段丢失(表现为"播放三国"只识别到"播放")。真实设备也是1x流式上行。
        CHUNK = 1920          # 60ms @16k/mono/int16 (960 样本)
        FRAME_S = 0.06
        n = len(buf)
        for i in range(0, n, CHUNK):
            if not self.client or gen != self._flush_gen:   # 断开 / 新一次按住 → 中止本段
                return
            t0 = time.time()
            self.client.send_audio_bin(buf[i:i + CHUNK])
            dt = FRAME_S - (time.time() - t0)   # 扣掉发送耗时, 维持≈1x节奏
            if dt > 0:
                time.sleep(dt)
        if self.client and gen == self._flush_gen:
            self.client.send_audio_finish()

    def _on_mic_frame(self, pcm: bytes):
        # 按住期间只累加, 不发送(松开后由 _flush_utterance 整段发)
        if self.talking:
            self._talk_buf.extend(pcm)

    def _on_audio_frame(self, mp3: bytes):
        # 下行二进制 mp3(对话 TTS)。有声书播放期间丢弃, 避免和书的 HTTP 流喂进同一
        # 解码器造成混流/杂音(固件里书与对话由 cias 层分开排队, 本工具单播放器故显式屏蔽)。
        if self.book_active:
            return
        self.player.feed(mp3)

    def _stop_book_local(self):
        """本地停止有声书播放(用户唤醒/打断/新指令时): 停下载 + 复位标志 + 清播放。"""
        self.book_active = False
        self.downloader.stop()

    def _start_book_after_tts(self, url: str, include_tts: bool):
        """等开播前的串场词 TTS 真正播完再拉书, 避免截断串场词(对齐固件 BOOK_WAIT_TTS)。后台线程执行。
        注意: 云端在 AUDIO_BOOK_PLAY 之后仍会续发串场词分句, 分句间 PCM 会瞬间见底, 故不能只看
        pending==0, 还要求'已无新下行音频到达 ≥700ms', 跨过分句间隙, 等最后几个字(如'疗毒')也播完。"""
        IDLE_DONE_MS = 700
        if include_tts and self.player.available():
            t = time.time()
            got_audio = False
            while time.time() - t < 65.0:
                if self.player.idle_ms() < 5000:      # 最近有音频 → 串场词已开始
                    got_audio = True
                done = (self.player.pending_bytes() == 0 and
                        self.player.idle_ms() > IDLE_DONE_MS)   # 排空且不再有新音频
                if got_audio and done:
                    break
                if not got_audio and time.time() - t > 5.0:
                    break            # 5s 都没收到任何串场词音频 → 无串场词, 直接开书
                time.sleep(0.1)
            time.sleep(0.15)         # 解码器尾帧余量
        self.player.reset()          # 串场词已放完, 清掉再开书
        self.book_active = True       # 进入有声书态: 屏蔽对话 INTERRUPT / 对话TTS二进制
        self.downloader.start(url)

    def _interrupt(self):
        if self.client:
            self._stop_book_local()
            self.player.reset()
            self.client.send_interrupt()

    def _stop_book(self):
        self.downloader.stop()
        if self.client:
            self.client.send_book_stop(finish=False)

    def _send_text_input(self):
        if self.client:
            t = self.vars["text_input"].get().strip()
            if t:
                self._stop_book_local()
                self.player.reset()
                self.client.send_text_input(t)

    def _send_tts(self):
        if self.client:
            t = self.vars["tts_input"].get().strip()
            if t:
                self._stop_book_local()
                self.player.reset()
                self.client.send_tts(t)

    # ─────────────────────────── 线程安全 UI 更新 ───────────────────────────
    def _log_threadsafe(self, level, text):
        self._q.put(("log", (level, text)))

    def _log(self, level, text):
        self.txt_log.insert("end", text + "\n", level)
        # 限制 GUI 文本框行数, 防过夜膨胀; 完整记录在落盘日志里
        if int(self.txt_log.index("end-1c").split(".")[0]) > 3000:
            self.txt_log.delete("1.0", "1500.0")
        if self.vars.get("autoscroll") is None or self.vars["autoscroll"].get():
            self.txt_log.see("end")   # 暂停滚动时不跳到底部
        self._file_write(text)

    def _file_write(self, text):
        if self.logfile:
            try:
                self.logfile.write(text + "\n")
                self.logfile.flush()
            except Exception:
                pass

    def _close_logfile(self):
        if getattr(self, "logfile", None):
            try:
                self.logfile.close()
            except Exception:
                pass
            self.logfile = None

    def _drain_queue(self):
        try:
            while True:
                kind, payload = self._q.get_nowait()
                self._handle(kind, payload)
        except queue.Empty:
            pass
        self.root.after(50, self._drain_queue)

    def _handle(self, kind, payload):
        if kind == "log":
            lvl, text = payload
            # 有声书下载"进度"健康度周期性刷屏 → 只写文件(面板由 _tick_stats 定时刷新, 不刷滚动日志)
            if "<BOOK-NET> 进度" in text:
                self._file_write(text)
            else:
                self._log(lvl, text)
        elif kind == "state":
            self.lbl_state.config(text=payload)
        elif kind == "asr":
            t, is_final = payload
            self.txt_conv.insert("end", f"[ASR{'✓' if is_final else '…'}] {t}\n")
            self.txt_conv.see("end")
        elif kind == "tts":
            self.txt_conv.insert("end", f"[TTS] {payload}\n")
            self.txt_conv.see("end")
        elif kind == "event":
            # 有声书播放期间, 云端对话侧的 INTERRUPT 不能清掉正在播的书(否则书念几个字就没声)
            if payload == "INTERRUPT" and not self.book_active:
                self.player.reset()
        elif kind == "book_play":
            info = payload
            self.txt_conv.insert("end", f"[有声书] {info['bookName']} / {info['chapterName']}\n")
            self.txt_conv.see("end")
            url = info.get("audioURL", "")
            if url:
                # 不立刻 reset: 先让开播前的串场词 TTS 播完(排空)再拉书, 否则截断串场词
                # (对齐固件 BOOK_WAIT_TTS)。在后台线程等待, 不阻塞 UI。
                threading.Thread(target=self._start_book_after_tts,
                                 args=(url, bool(info.get("includeTTS", True))),
                                 daemon=True).start()
        elif kind == "book_stop":
            self.book_active = False
            self.downloader.stop()
        elif kind == "book_finished":
            # 本章正文在扬声器上真正播完 → 上报 finish=true, 服务端据此下发下一章 AUDIO_BOOK_PLAY
            if self.client:
                self.client.send_book_stop(finish=True)
            self.book_active = False
            self.status_vars["book_net"].set("本章完, 请求下一章")
        elif kind == "disconnect":
            self.book_active = False
            self.downloader.stop()
        elif kind == "hb":
            self._update_hb(*payload)
        elif kind == "mic_ready":
            self._on_mic_ready()

    def _update_hb(self, key, iv):
        # 原地刷新状态面板 + 只写文件(不刷滚动日志)
        cnt = self._hb_cnt.get(key, 0) + 1
        self._hb_cnt[key] = cnt
        var = self.status_vars.get(key)
        lbl = self.status_labels.get(key)
        if var is None:
            return
        if key == "ws_ping":
            var.set(f"已发 {cnt} 次")
            color = "#87d787"
            fileline = None   # WS PING 发送不单独记文件(PONG 记即可)
        elif key == "ws_pong":
            var.set(f"+{iv:.0f}ms  #{cnt}")
            color = "#ff5555" if iv > 20000 else "#5fd7ff"
            fileline = f"<WSPP> PONG +{iv:.0f}ms"
        elif key == "bping":
            flag = " !" if iv > 1800 else ""
            var.set(f"+{iv:.0f}ms{flag}  #{cnt}")
            color = "#e0b020" if iv > 1800 else "#87d787"
            fileline = f"<BPING> sent +{iv:.0f}ms"
        elif key == "bpang":
            flag = " 慢!" if iv > 2500 else ""
            var.set(f"+{iv:.0f}ms{flag}  #{cnt}")
            color = "#ff5555" if iv > 2500 else "#5fd7ff"
            fileline = f"<BPANG> +{iv:.0f}ms"
        else:
            return
        if lbl is not None:
            lbl.config(fg=color)
        if fileline:
            self._file_write(f"[{time.strftime('%H:%M:%S')}] {fileline}")

    def _tick_stats(self):
        if self.client:
            s = self.client.stat
            self.lbl_stat.config(
                text=(f"连接{s['connects']} 重连{s['reconnects']} | WS_PONG {s['ws_pong']} | "
                      f"书PING {s['book_ping_sent']} 书PANG {s['book_pang_recv']} | "
                      f"下行{s['bin_recv_bytes']//1024}KB | "
                      f"就绪={'是' if self.client.chat_ready else '否'}"))
        # 有声书状态: 下载~1s即完但播放数分钟, 故面板改由此定时刷新(显示下载% + 播放缓冲秒数),
        # 而不是绑在偶发的下载日志上(否则"一直不动")。
        if self.book_active:
            pct = self.downloader.progress_pct()
            buf = self.player.buffered_seconds()
            if self.downloader.downloading:
                dl = f"下载{pct}%" if pct >= 0 else "下载中"
            else:
                dl = "下载完"
            self.status_vars["book_net"].set(f"{dl} 缓冲{buf:.0f}s")
            self.status_labels["book_net"].config(fg="#87d787" if buf > 3 else "#e0b020")
        self.root.after(500, self._tick_stats)

    def _on_close(self):
        try:
            self._disconnect()
            self.player.close()
        except Exception:
            pass
        self._close_logfile()
        self.root.destroy()


def main():
    root = tk.Tk()
    App(root)
    root.mainloop()


if __name__ == "__main__":
    main()
