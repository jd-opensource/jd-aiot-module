"""
JoyInside 云 WebSocket 客户端 —— 复刻 ESP32 固件的连接/会话/心跳/掉线行为。

对齐固件:
  - joyinside.c   : WS 配置(ping 15s / no-PONG 60s 判死)、事件分发、二进制=mp3
  - joyinside_book.c : 有声书 AUDIO_BOOK_PING 每 1s、PANG 监控、掉线诊断埋点
  - main.c        : 唤醒→connect→chat_update 编排

诊断是本工具的第一目的: 把"播书期近乎空闲的 WS"原样搬到 PC 上跑, 看掉线是否复现。
若 PC 上同样掉线 → 服务端问题, 不是 ESP32。

依赖: websocket-client
"""
import json
import threading
import time
import traceback

import websocket  # websocket-client

import protocol


# WS 配置 —— 与 joyinside.c 的 esp_websocket_client_config_t 对齐
WS_PING_INTERVAL_S = 15      # 每 15s 发一个 WS PING
WS_NO_PONG_DEAD_S = 60       # 连续 60s 收不到 PONG 判死(对齐 pingpong_timeout_sec=60)
BOOK_PING_INTERVAL_S = 1.0   # 有声书心跳 ≤2s, 固件取 1s


def _ts() -> str:
    return time.strftime("%H:%M:%S") + f".{int(time.time() * 1000) % 1000:03d}"


class CloudClient:
    """
    单连接的云客户端。所有回调都在内部线程触发, GUI 侧需自行切回主线程刷新。

    回调 (均可为 None):
      on_log(level, text)          诊断日志; level in {info,warn,err,rx,tx}
      on_state(state)              连接状态字符串
      on_asr(text, is_final)       ASR 文本
      on_tts_sentence(text)        TTS 字幕
      on_event(event_type)         其它 EVENT 子事件
      on_book_play(info: dict)     收到 AUDIO_BOOK_PLAY, info 含 bookId/chapterId/audioURL/...
      on_book_stop()               收到 AUDIO_BOOK_STOP
      on_audio(mp3_bytes)          下行二进制 mp3 分片
      on_disconnect(reason)        断开(reason 已分类)
    """

    def __init__(self, creds: dict, callbacks: dict | None = None,
                 input_codec: str = "pcm", auto_reconnect: bool = True):
        self.creds = creds                 # accessKeyId/accessKeySecret/botId/did/deviceToken
        self.cb = callbacks or {}
        self.input_codec = input_codec
        self.auto_reconnect = auto_reconnect

        self.ws: websocket.WebSocketApp | None = None
        self.mid = protocol.gen_uuid()     # 单会话共用一个 mid
        self.connected = False
        self.chat_ready = False            # 收到 SERVER_VOICE_CHAT_UPDATED 才为真

        self._want_run = False
        self._send_lock = threading.Lock()   # 串行化 WS 发送(麦克风/书心跳/主线程并发)
        self._ws_thread: threading.Thread | None = None
        self._ping_thread: threading.Thread | None = None
        self._book_ping_thread: threading.Thread | None = None
        self._reconnect_count = 0

        self._last_pong = 0.0              # 最近一次收到 WS PONG 的时刻
        self._last_pang = 0.0             # 最近一次收到 AUDIO_BOOK_PANG 的时刻
        self._book_active = False
        self._book_cur = None              # 当前书 (bookId, chapterId)
        self._disconnect_reason = None

        # 统计
        self.stat = {"connects": 0, "reconnects": 0, "ws_pong": 0,
                     "book_ping_sent": 0, "book_pang_recv": 0, "bin_recv_bytes": 0}

    # ─────────────── 日志 ───────────────
    def log(self, level, text):
        cb = self.cb.get("on_log")
        line = f"[{_ts()}] {text}"
        if cb:
            cb(level, line)
        else:
            print(line)

    def _emit(self, name, *args):
        cb = self.cb.get(name)
        if cb:
            try:
                cb(*args)
            except Exception:
                self.log("err", f"回调 {name} 异常:\n{traceback.format_exc()}")

    # ─────────────── 连接生命周期 ───────────────
    def start(self):
        if self._want_run:
            return
        self._want_run = True
        self._reconnect_count = 0
        self._ws_thread = threading.Thread(target=self._run_loop, daemon=True)
        self._ws_thread.start()

    def stop(self):
        self._want_run = False
        self._stop_book()
        if self.ws:
            try:
                self.ws.close()
            except Exception:
                pass

    def _run_loop(self):
        """带有界退避重连的连接循环(对齐 main.c 的 schedule_reconnect 思路)。"""
        while self._want_run:
            self._connect_once()
            if not self._want_run or not self.auto_reconnect:
                break
            self._reconnect_count += 1
            self.stat["reconnects"] += 1
            backoff = min(2 * self._reconnect_count, 30)
            self.log("warn", f"reconnect attempt {self._reconnect_count}/∞, {backoff}s 后重连")
            for _ in range(int(backoff * 10)):
                if not self._want_run:
                    return
                time.sleep(0.1)

    def _connect_once(self):
        uri, info = protocol.build_cloud_uri(
            self.creds["accessKeyId"], self.creds["accessKeySecret"], self.creds["botId"])
        self.mid = protocol.gen_uuid()
        self.chat_ready = False
        self._disconnect_reason = None
        self.log("info", f"连接中... sign={info['accessSign']} req={info['requestId'][:8]}")
        self.log("info", f"URI: {uri}")

        self.ws = websocket.WebSocketApp(
            uri,
            on_open=self._on_open,
            on_data=self._on_data,
            on_pong=self._on_pong,
            on_ping=self._on_ping,
            on_close=self._on_close,
            on_error=self._on_error,
        )
        # 用库自身的 ping 只作保活; no-PONG 判死用我们自己的看门狗以便精确记录时刻与原因。
        try:
            self.ws.run_forever(ping_interval=0, skip_utf8_validation=True)
        except Exception:
            self.log("err", f"run_forever 异常:\n{traceback.format_exc()}")

    # ─────────────── WS 事件 ───────────────
    def _on_open(self, ws):
        self.connected = True
        self.stat["connects"] += 1
        self._last_pong = time.time()
        self.log("info", "joyinside cloud connected")   # 对齐固件计数关键字
        self._emit("on_state", "已连接(等待会话就绪)")
        # 连上立即发会话初始化(对齐 joyinside_cloud_connected → chat_update)
        self._send_text(protocol.msg_chat_update(
            self.mid, self.creds["did"], self.creds["botId"],
            self.creds["deviceToken"], self.input_codec), tag="CHAT_UPDATE")
        # 启动 WS 心跳看门狗
        self._ping_thread = threading.Thread(target=self._ping_loop, daemon=True)
        self._ping_thread.start()

    def _on_data(self, ws, data, opcode, fin):
        # opcode: 0x1 text, 0x2 binary
        if opcode == websocket.ABNF.OPCODE_BINARY:
            n = len(data)
            self.stat["bin_recv_bytes"] += n
            self._emit("on_audio", data)   # 下行 mp3 分片
            return
        if opcode == websocket.ABNF.OPCODE_TEXT:
            text = data if isinstance(data, str) else data.decode("utf-8", "replace")
            self._on_text(text)

    def _on_text(self, text):
        # 一帧内可能粘包多条 JSON(对齐固件 cJSON_ParseWithOpts 循环)
        idx = 0
        dec = json.JSONDecoder()
        text = text.strip()
        while idx < len(text):
            try:
                obj, end = dec.raw_decode(text, idx)
            except json.JSONDecodeError:
                break
            self._dispatch(obj)
            idx = end
            while idx < len(text) and text[idx] in " \r\n\t":
                idx += 1

    def _dispatch(self, root: dict):
        ctype = root.get("contentType", "?")
        content = root.get("content") or {}
        etype = content.get("eventType", "") if isinstance(content, dict) else ""

        # 有声书心跳应答: 记录间隔(对齐固件 <BPANG> 埋点), 不整条刷屏
        if ctype == "AUDIO_BOOK" and etype in ("AUDIO_BOOK_PANG", "AUDIO_BOOK_PONG"):
            now = time.time()
            iv = (now - self._last_pang) * 1000 if self._last_pang else -1
            self._last_pang = now
            self.stat["book_pang_recv"] += 1
            self._emit("on_bpang", iv)   # 送状态面板(不刷滚动日志)
            return

        code = root.get("code")
        if code is not None and code != 200:
            self.log("warn", f"<CLOUD-RX> {ctype} {etype} code={code} (非200)")
            return
        self.log("rx", f"<CLOUD-RX> {ctype} {etype}")

        if ctype == "ASR":
            t = content.get("text", "")
            is_final = content.get("textType") == "IS_FINAL"
            if t:
                self._emit("on_asr", t, is_final)
        elif ctype == "AUDIO_BOOK":
            self._book_event(etype, content.get("eventData") or {})
        elif ctype == "EVENT" or ctype == "AGENT":
            self._server_event(etype, content.get("eventData") or {})

    def _server_event(self, etype, data):
        if etype == "SERVER_VOICE_CHAT_UPDATED":
            self.chat_ready = True
            self.log("info", "会话就绪 SERVER_VOICE_CHAT_UPDATED, 可上行音频")
            self._emit("on_state", "会话就绪")
        elif etype == "TTS_SENTENCE_START":
            self._emit("on_tts_sentence", data.get("text", ""))
        elif etype in ("VOICE_CHAT_EXIT_EVENT",):
            self.log("info", "服务端要求退出会话")
        self._emit("on_event", etype)

    def _book_event(self, etype, data):
        if etype == "AUDIO_BOOK_PLAY":
            info = {
                "bookId": data.get("bookId", ""),
                "chapterId": data.get("chapterId", ""),
                "audioURL": data.get("audioURL", ""),
                "bookName": data.get("bookName", "?"),
                "chapterName": data.get("chapterName", "?"),
                "includeTTS": data.get("includeTTS", True),
            }
            self.log("info", f"book play: {info['bookName']} / {info['chapterName']} "
                             f"url={info['audioURL']}")
            self._book_cur = (info["bookId"], info["chapterId"])
            self._start_book_ping()
            self._emit("on_book_play", info)
        elif etype == "AUDIO_BOOK_STOP":
            self.log("info", "book stop (from cloud)")
            self._stop_book()
            self._emit("on_book_stop")

    def _on_ping(self, ws, msg):
        self.log("rx", "Recv WS PING (自动回 PONG)")

    def _on_pong(self, ws, msg):
        now = time.time()
        iv = (now - self._last_pong) * 1000 if self._last_pong else -1
        self._last_pong = now
        self.stat["ws_pong"] += 1
        self._emit("on_ws_pong", iv)   # 送状态面板(不刷滚动日志)

    def _on_close(self, ws, code, reason):
        self.connected = False
        self.chat_ready = False
        if self._disconnect_reason is None:
            if code is not None:
                self._disconnect_reason = f"服务端close帧 code={code} reason={reason}"
            else:
                self._disconnect_reason = "TCP FIN / 连接关闭(无close帧)"
        self.log("warn", f"WebSocket closed: {self._disconnect_reason}")
        self._stop_book()
        self._emit("on_state", "已断开")
        self._emit("on_disconnect", self._disconnect_reason)

    def _on_error(self, ws, error):
        # TCP 读错/复位等
        self._disconnect_reason = f"TCP/TLS读错(对端断): {type(error).__name__}: {error}"
        self.log("err", f"WebSocket error: {self._disconnect_reason}")

    # ─────────────── WS 心跳看门狗 ───────────────
    def _ping_loop(self):
        """每 15s 发 WS PING; 60s 无 PONG 判死并断开(对齐固件语义, 便于复现)。"""
        while self._want_run and self.connected:
            time.sleep(WS_PING_INTERVAL_S)
            if not (self._want_run and self.connected):
                break
            try:
                if self.ws and self.ws.sock:
                    self.ws.sock.ping()
                    self._emit("on_ws_ping", 0)   # 送状态面板(不刷滚动日志)
            except Exception as e:
                self.log("warn", f"发 PING 失败: {e}")
                break
            if time.time() - self._last_pong > WS_NO_PONG_DEAD_S:
                self._disconnect_reason = f"no PONG received ({WS_NO_PONG_DEAD_S}s 无PONG判死)"
                self.log("err", f"<no PONG> {self._disconnect_reason}")
                try:
                    self.ws.close()
                except Exception:
                    pass
                break

    # ─────────────── 有声书心跳 ───────────────
    def _start_book_ping(self):
        if self._book_active:
            return
        self._book_active = True
        self._last_pang = time.time()
        self._book_ping_thread = threading.Thread(target=self._book_ping_loop, daemon=True)
        self._book_ping_thread.start()
        self.log("info", "有声书心跳启动 (AUDIO_BOOK_PING @1s)")

    def _stop_book(self):
        self._book_active = False
        self._book_cur = None

    def _book_ping_loop(self):
        last = 0.0
        while self._want_run and self.connected and self._book_active:
            now = time.time()
            iv = (now - last) * 1000 if last else -1
            last = now
            ok = self._send_text(protocol.msg_book_ping(self.mid), tag="BPING", quiet=True)
            if ok:
                self.stat["book_ping_sent"] += 1
                self._emit("on_bping", iv)   # 送状态面板(不刷滚动日志)
            else:
                self.log("err", "<BPING-OUT> FAIL (socket断/背压, 未发出)")
            time.sleep(BOOK_PING_INTERVAL_S)

    # ─────────────── 主动上行 ───────────────
    def _send_text(self, text: str, tag="", quiet=False) -> bool:
        if not (self.ws and self.connected):
            return False
        try:
            with self._send_lock:
                self.ws.send(text, opcode=websocket.ABNF.OPCODE_TEXT)
            if not quiet:
                self.log("tx", f"<TX-{tag}> {text[:120]}{'...' if len(text) > 120 else ''}")
            return True
        except Exception as e:
            self.log("err", f"发送 {tag} 失败: {e}")
            return False

    def send_audio_bin(self, pcm_or_opus: bytes) -> bool:
        """上行音频二进制帧。仅在会话就绪后才真正发(对齐 chat_ready 门控)。"""
        if not (self.ws and self.connected and self.chat_ready):
            return False
        try:
            with self._send_lock:
                self.ws.send(pcm_or_opus, opcode=websocket.ABNF.OPCODE_BINARY)
            return True
        except Exception:
            return False

    def send_interrupt(self):
        self._send_text(protocol.msg_interrupt(self.mid), tag="INTERRUPT")

    def send_audio_finish(self):
        self._send_text(protocol.msg_audio_finish(self.mid), tag="AUDIO_FINISH")

    def send_text_input(self, text: str):
        self._send_text(protocol.msg_text_input(self.mid, text), tag="TEXT")

    def send_tts(self, text: str):
        self._send_text(protocol.msg_text_to_speech(self.mid, text), tag="TTS")

    def send_book_stop(self, progress=0, finish=False):
        if self._book_cur:
            bid, cid = self._book_cur
            self._send_text(protocol.msg_book_stop(self.mid, bid, cid, progress, finish),
                            tag="BOOK_STOP")
