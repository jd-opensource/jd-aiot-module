# -*- coding: utf-8 -*-
"""
JOYINSIDE AI 对话云客户端 —— 模拟 svc_ai_cloud 的连云全流程。

链路:
  1. fetch_token(): POST getToken -> accessToken -> POST device/register -> botId
  2. connect():     WSS wss://joyinside.jd.com/soulmate/voiceCall/v4?<签名params>
  3. session_begin(): 发 CLIENT_VOICE_CHAT_UPDATE (可选带 deviceToken JWT)
  4. send_text_to_speech / send_interrupt / book_play / book_stop / book_ping

网络在独立线程, 通过回调把事件投回 GUI 线程。
对照源码: ai_auth.c / ai_ws_params.c / ai_ws_client.c / ai_outbound.c / ai_session.c
"""

import json
import time
import uuid
import threading

import requests
import websocket  # websocket-client

from joyinside import crypto

GET_TOKEN_URL = "https://joyinside.jd.com/auth/getToken"
DEVICE_REGISTER_URL = "https://joyinside.jd.com/device/register"
WS_BASE_URI = "wss://joyinside.jd.com/soulmate/voiceCall/v4"
WS_VERSION = "V2"

# 心跳/超时 (对照 ai_ws_client.c; websocket-client 要求 ping_interval > ping_timeout)
WS_PING_INTERVAL_SEC = 15
WS_PINGPONG_TIMEOUT_SEC = 10
WS_CONNECT_TIMEOUT_MS = 5000


def _timestamp_ms_str():
    """毫秒时间戳字符串 (对照 joyinside_timestamp_ms_str)。"""
    return str(int(time.time() * 1000))


def _random_nonce(n=16):
    """随机 hex nonce。getToken 用 32 字符, WSS 用 16 字符。"""
    import secrets
    return secrets.token_hex(n)


def _random_mid():
    """16 随机字节 -> 32 hex (对照 ai_outbound.c mid_generate)。"""
    import secrets
    return secrets.token_hex(16)


class JoyinsideClient:
    """JOYINSIDE 链路。所有回调在 worker 线程触发, GUI 侧需线程间投递。"""

    def __init__(self, creds, on_event):
        """
        creds: config["joyinside"] 字典
        on_event: 回调 fn(event_dict), 在网络线程调用
                  event_dict 形如:
                    {"type": "log", "level": "I", "msg": "..."}
                    {"type": "state", "connected": bool}
                    {"type": "token", "accessToken": ..., "botId": ...}
                    {"type": "frame", "dir": "rx", "contentType": ..., "summary": ..., "raw": ...}
        """
        self.creds = creds
        self._on_event = on_event
        self._ws = None
        self._thread = None
        self._lock = threading.Lock()
        self._mid = ""
        self._connected = False

    # ---- 日志/状态投递 ----------------------------------------------------
    def _emit(self, **kw):
        if self._on_event is None:
            return   # 已断开: 旧线程事件不投递
        try:
            self._on_event(kw)
        except Exception:
            pass

    def _log(self, level, msg):
        self._emit(type="log", level=level, msg=msg)

    # ---- 1. token 获取 (ai_auth.c) ----------------------------------------
    def fetch_token(self):
        """同步流程: getToken -> register。返回 (accessToken, botId) 或抛异常。"""
        ak_id = self.creds.get("accessKeyID", "")
        ak_secret = self.creds.get("accessKeySecret", "")
        vendor_id = self.creds.get("vendorId", "")
        app_id = self.creds.get("appId", "")
        sn = self.creds.get("sn", "")

        if not ak_id or not ak_secret:
            raise ValueError("accessKeyID/Secret 未填")

        # --- getToken: 四键签名 (无 botId) ---
        timestamp = _timestamp_ms_str()
        nonce = _random_nonce(16)
        sign = crypto.joyinside_sign(ak_id, ak_secret, timestamp, nonce, bot_id=None)
        body = {
            "accessVersion": "V2",
            "accessTimestamp": timestamp,
            "accessNonce": nonce,
            "accessKeyId": ak_id,
            "accessSign": sign,
            "vendorId": vendor_id,
        }
        self._log("I", "POST getToken ...")
        r = requests.post(GET_TOKEN_URL, json=body,
                          headers={"Content-Type": "application/json"},
                          timeout=10)
        self._log("I", "getToken HTTP %d" % r.status_code)
        root = r.json()
        # 服务端返回 {code:0, accessToken, expireIn, refreshToken, ...}
        # code==0 即成功 (非 0 时 msg 为错误描述)
        if root.get("code") != 0:
            raise RuntimeError("getToken code=%s msg=%s"
                               % (root.get("code"), root.get("msg")))
        access_token = root.get("accessToken")
        if not access_token:
            raise RuntimeError("getToken 缺 accessToken")

        # --- device/register: 拿 botId ---
        if not sn:
            raise ValueError("sn 未填, 无法 register")
        sn_md5 = crypto.md5_hex(sn)
        reg_body = {
            "appId": app_id,
            "deviceId": "%s#%s" % (sn, sn_md5),
            "type": "PHYSICAL_ROBOT",
            "vendorId": vendor_id,
            "name": "JD_AIoT",
            "resourceAuthedList": ["WANG_YI_CLOUD"],
        }
        reg_header = {
            "Authorization": "Bearer %s" % access_token,
            "Content-Type": "application/json; charset=utf-8",
        }
        self._log("I", "POST device/register ...")
        r2 = requests.post(DEVICE_REGISTER_URL, json=reg_body, headers=reg_header,
                          timeout=10)
        self._log("I", "register HTTP %d" % r2.status_code)
        root2 = r2.json()
        if root2.get("state") != "SUCCESS":
            raise RuntimeError("register state=%s" % root2.get("state"))
        bot_id = root2.get("data")
        if not bot_id or not isinstance(bot_id, str):
            raise RuntimeError("register 缺 botId")

        self.creds["botId"] = bot_id
        self._emit(type="token", accessToken=access_token, botId=bot_id)
        self._log("I", "botId=%s" % bot_id)
        return access_token, bot_id

    # ---- 2. WSS 连接 (ai_ws_params.c + ai_ws_client.c) --------------------
    def _build_signed_uri(self):
        """对照 ai_ws_generate_auth_params: 五键签名 (带 botId)。"""
        ak_id = self.creds.get("accessKeyID", "")
        ak_secret = self.creds.get("accessKeySecret", "")
        bot_id = self.creds.get("botId", "")
        if not ak_id or not ak_secret or not bot_id:
            raise ValueError("WS 凭据不全 (accessKey/botId)")

        nonce = _random_nonce(16)
        timestamp = _timestamp_ms_str()
        sign = crypto.joyinside_sign(ak_id, ak_secret, timestamp, nonce, bot_id=bot_id)

        request_id = str(uuid.uuid4())
        session_id = "%s-%s" % (request_id, timestamp)

        params = ("?interruptCleanAsrBuf=true&feature=AUDIO_BOOK_V2&botId=%s"
                  "&sessionId=%s&requestId=%s&accessKeyId=%s"
                  "&accessTimestamp=%s&accessNonce=%s&accessVersion=%s&accessSign=%s"
                  % (bot_id, session_id, request_id, ak_id,
                     timestamp, nonce, WS_VERSION, sign))
        return WS_BASE_URI + params

    def connect(self):
        if self._thread and self._thread.is_alive():
            return
        self._thread = threading.Thread(target=self._run, name="joyinside-ws",
                                         daemon=True)
        self._thread.start()

    def disconnect(self):
        """后台关闭: 主线程不阻塞。立即标记断开并失效事件回调 ——
        旧线程残留的 state 事件不再投递给 GUI, 避免干扰下次连接。"""
        self._connected = False        # 立即标记: GUI 的 connected guard 不再挡重连
        self._on_event = None         # 失效: run_forever 退出时的 state=False 不再投递
        ws = self._ws
        self._ws = None
        if ws is None:
            return

        def _close():
            try:
                ws.keep_running = False
            except Exception:
                pass
            try:
                ws.close()
            except Exception:
                pass

        threading.Thread(target=_close, daemon=True).start()

    def _run(self):
        try:
            uri = self._build_signed_uri()
        except Exception as e:
            self._log("E", "建连失败: %s" % e)
            return
        self._log("I", "WSS connecting ...")
        try:
            self._ws = websocket.WebSocketApp(
                uri,
                on_open=self._on_open,
                on_message=self._on_message,
                on_error=self._on_error,
                on_close=self._on_close,
            )
            self._ws.run_forever(
                ping_interval=WS_PING_INTERVAL_SEC,
                ping_timeout=WS_PINGPONG_TIMEOUT_SEC,
            )
        except Exception as e:
            self._log("E", "WSS 异常: %s" % e)
        finally:
            self._connected = False
            self._emit(type="state", connected=False)

    # ---- WS 回调 ---------------------------------------------------------
    def _on_open(self, ws):
        self._connected = True
        self._emit(type="state", connected=True)
        self._log("I", "WebSocket connected")
        # 对齐固件: WSS 连上即发 CLIENT_VOICE_CHAT_UPDATE 建立会话
        self.session_begin()

    def _on_close(self, ws, code, reason):
        self._connected = False
        self._emit(type="state", connected=False)
        self._log("W", "WebSocket closed code=%s reason=%s" % (code, reason))

    def _on_error(self, ws, error):
        self._log("E", "WebSocket error: %s" % error)

    def _on_message(self, ws, message):
        """TEXT 帧: JSON 解析; BINARY 帧: 这里 websocket-client 走 on_message,
        二进制以 bytes 到达。"""
        if isinstance(message, (bytes, bytearray)):
            self._emit(type="frame", dir="rx", contentType="BINARY",
                       summary="TTS mp3 %d bytes" % len(message),
                       raw="<binary %d bytes>" % len(message),
                       data=bytes(message))
            return
        try:
            root = json.loads(message)
        except Exception as e:
            self._log("W", "JSON 解析失败: %s" % e)
            return
        code = root.get("code")
        ct = root.get("contentType", "")
        content = root.get("content", {})
        summary = _summarize_rx(ct, content)
        self._emit(type="frame", dir="rx", contentType=ct,
                   summary=summary, raw=_pretty(root))

    # ---- 3. 会话消息 (ai_outbound.c) --------------------------------------
    def _send_json(self, obj):
        if not self._ws or not self._connected:
            self._log("W", "未连接, 丢弃发送")
            return False
        text = json.dumps(obj, ensure_ascii=False)
        with self._lock:
            try:
                self._ws.send(text)
            except Exception as e:
                self._log("E", "send 失败: %s" % e)
                return False
        self._emit(type="frame", dir="tx", contentType=obj.get("contentType", ""),
                   summary=obj.get("content", {}).get("eventType", ""),
                   raw=_pretty(obj))
        return True

    def session_begin(self):
        """CLIENT_VOICE_CHAT_UPDATE (ai_outbound.c:41)。
        device_token 就绪则带 features.mcp JWT, 否则 audio-only。"""
        self._mid = _random_mid()
        sn = self.creds.get("sn", "")
        bot_id = self.creds.get("botId", "")
        dev_token = self.creds.get("deviceToken", "")

        features = ""
        if sn and bot_id and dev_token:
            try:
                jwt = crypto.jwt_hs256(sn, dev_token)
                features = (',"features":{"mcp":{"serverInfo":{"label":"jd-iot",'
                            '"properties":{"did":"%s","botId":"%s",'
                            '"deviceToken":"Bearer %s"}}}}'
                            % (sn, bot_id, jwt))
            except Exception as e:
                self._log("W", "JWT 生成失败, 走 audio-only: %s" % e)

        obj = json.loads('{"mid":"%s","contentType":"EVENT","content":{'
                         '"eventType":"CLIENT_VOICE_CHAT_UPDATE","eventData":{'
                         '"audio":{"binary":true,"output":{"codec":"mp3",'
                         '"frameSizeMs":"20","sampleRate":"16000",'
                         '"enableOpusCbr":true},"input":{"codec":"opus",'
                         '"sampleRate":"16000"}}%s}}}' % (self._mid, features))
        return self._send_json(obj)

    def send_interrupt(self):
        """CLIENT_INTERRUPT (ai_outbound.c:119)。先发 CLIENT_AUDIO_FINISH 清缓存。"""
        self._send_json({"mid": self._mid, "contentType": "EVENT",
                         "content": {"eventType": "CLIENT_AUDIO_FINISH"}})
        return self._send_json({"mid": self._mid, "contentType": "EVENT",
                                "content": {"eventType": "CLIENT_INTERRUPT"}})

    def send_text_to_speech(self, text):
        """CLIENT_INPUT_TEXT_TO_SPEECH (ai_outbound.c:151) —— 请求音频合成: 仅朗读文本,
        不触发智能体对话 (joyinside 文档「请求音频合成」)。文字对话请用 send_text_chat。"""
        if not self._mid:
            self._log("W", "无 session mid, 先开始会话")
            return False
        obj = {"mid": self._mid, "contentType": "EVENT",
               "content": {"eventType": "CLIENT_INPUT_TEXT_TO_SPEECH",
                           "eventData": {"text": text}}}
        return self._send_json(obj)

    def send_text_chat(self, text):
        """发送对话内容 (TEXT) —— 真正的文字对话。
        对照 joyinside 文档「发送对话内容」: contentType=TEXT, content.input;
        提交后服务端流式回复文本字幕 + 流式音频。每个请求用新 mid。"""
        if not self._mid:
            self._log("W", "无 session mid, 先开始会话")
            return False
        obj = {"mid": _random_mid(), "contentType": "TEXT",
               "content": {"input": text}}
        return self._send_json(obj)

    def update_voice_config(self, sample_rate=None, voice_speed=None,
                            voice_volume=None, voice_id=None, role_code=None):
        """更新语音对话配置 (CLIENT_VOICE_CHAT_UPDATE) —— 合成参数。
        对照 joyinside 文档「更新语音对话配置」; voiceId 为文档注释字段,
        服务端仍在用 (CFG_BOT_EVENT 下发), 尝试传。"""
        if not self._mid:
            self._log("W", "无 session mid, 先开始会话")
            return False
        audio = {"output": {"codec": "mp3"}}
        if sample_rate:
            audio["output"]["sampleRate"] = str(sample_rate)
        timbre = {}
        if voice_speed:
            timbre["voiceSpeed"] = float(voice_speed)
        if voice_volume:
            timbre["voiceVolume"] = float(voice_volume)
        if voice_id:
            timbre["voiceId"] = str(voice_id)
        if timbre:
            audio["timbre"] = timbre
        event_data = {"audio": audio}
        if role_code:
            event_data["chat"] = {"roleCode": str(role_code)}
        obj = {"mid": self._mid, "contentType": "EVENT",
               "content": {"eventType": "CLIENT_VOICE_CHAT_UPDATE",
                           "eventData": event_data}}
        return self._send_json(obj)

    def send_tts_synthesis(self, text, pitch=None, emotion=None):
        """请求音频合成 (CLIENT_INPUT_TEXT_TO_SPEECH) —— 仅合成语音,
        不触发智能体。返回流式 mp3 (BINARY)。pitch/emotion 为官方引擎参数
        (vocal.jd.com 工具: pit -5~5, emo 0-6), WS 协议未公开, 服务端可能忽略。"""
        if not self._mid:
            self._log("W", "无 session mid, 先开始会话")
            return False
        ed = {"text": text}
        if pitch is not None:
            ed["pitch"] = float(pitch)
        if emotion:
            ed["emotion"] = str(emotion)
        obj = {"mid": _random_mid(), "contentType": "EVENT",
               "content": {"eventType": "CLIENT_INPUT_TEXT_TO_SPEECH",
                           "eventData": ed}}
        return self._send_json(obj)

    def book_play(self, book_id, chapter_id):
        """AUDIO_BOOK_PLAY (ai_outbound.c:192)。"""
        if not self._mid:
            self._log("W", "无 session mid, 先开始会话")
            return False
        obj = {"mid": self._mid, "t": _timestamp_ms_str(),
               "contentType": "AUDIO_BOOK",
               "content": {"eventType": "AUDIO_BOOK_PLAY",
                           "eventData": {"bookId": book_id,
                                         "chapterId": chapter_id}}}
        return self._send_json(obj)

    def book_stop(self, book_id, chapter_id, progress=0, finish=False):
        obj = {"mid": self._mid, "t": _timestamp_ms_str(),
               "contentType": "AUDIO_BOOK",
               "content": {"eventType": "AUDIO_BOOK_STOP",
                           "eventData": {"bookId": book_id,
                                         "chapterId": chapter_id,
                                         "progress": progress,
                                         "finish": finish}}}
        return self._send_json(obj)

    def book_ping(self):
        obj = {"mid": self._mid, "t": _timestamp_ms_str(),
               "contentType": "AUDIO_BOOK",
               "content": {"eventType": "AUDIO_BOOK_PING", "eventData": {}}}
        return self._send_json(obj)

    # ---- 状态查询 --------------------------------------------------------
    @property
    def connected(self):
        return self._connected


# ---------------------------------------------------------------------------
# 下行帧摘要 (ai_session.c 的 contentType/eventType 分发)
# ---------------------------------------------------------------------------
def _summarize_rx(content_type, content):
    if not isinstance(content, dict):
        return ""
    et = content.get("eventType", "")
    if content_type == "EVENT":
        return et
    if content_type == "ASR":
        text = content.get("text", "")
        tt = content.get("textType", "")
        return "%s %s: %s" % (tt, et, text)
    if content_type == "AUDIO_BOOK":
        ed = content.get("eventData", {})
        if et == "AUDIO_BOOK_PLAY":
            return "PLAY book=%s chapter=%s" % (ed.get("bookId"), ed.get("chapterId"))
        return et
    if content_type == "TTS":
        return "audioBase64 len=%d" % len(content.get("audioBase64", ""))
    return content_type


def _pretty(obj):
    return json.dumps(obj, ensure_ascii=False, indent=2)
