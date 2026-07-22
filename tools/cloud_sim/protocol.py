"""
JoyInside 云连接协议实现 —— 与 ESP32 固件严格对齐。

参考固件源:
  - main/joyinside_ai_cloud/ws_params.c        : URL 参数与鉴权拼接
  - main/joyinside_ai_cloud/hmac_signature.c   : accessSign = HMAC-MD5
  - main/joyinside_ai_cloud/jwt.c              : deviceToken = HS256 JWT
  - main/joyinside_ai_cloud/audio_message.c    : 各上行 JSON 报文构造
  - docs/应用开发指南.md 第 8 章               : 权威协议说明

本模块只做"纯数据"——生成 URL / 签名 / 报文字符串，不含任何 IO。
"""
import base64
import hashlib
import hmac
import json
import time
import uuid

# 固件写死的对话云 WSS 基址 (joyinside.c: JOYINSIDE_CLOUD_URI)
CLOUD_URI = "wss://joyinside.jd.com/soulmate/voiceCall/v4"
CLOUD_VERSION = "V2"  # joyinside.c: CLOUD_VERSION

# 文档给出的默认 AccessKey ID (params.h)，仅作占位提示，真实值以设备为准
DEFAULT_ACCESSKEY_ID = "9bd7f169bb504ceab47abcbd"


def now_ms_str() -> str:
    """epoch 毫秒字符串 —— 对齐 joyinside_timestamp_ms_str。"""
    return str(int(time.time() * 1000))


def now_sec() -> int:
    """epoch 秒 —— 对齐 joyinside_get_timestamp_sec (JWT payload)。"""
    return int(time.time())


def gen_uuid() -> str:
    """UUID 字符串 —— 对齐 uuid_generate。"""
    return str(uuid.uuid4())


def _b64url_nopad(raw: bytes) -> str:
    """base64url 且去掉 '=' 填充 —— 对齐 jwt.c 的 base64url_encode。"""
    return base64.urlsafe_b64encode(raw).decode("ascii").rstrip("=")


# ─────────────────────────── 鉴权签名 ───────────────────────────

def cloud_signature(access_key_id: str, access_key_secret: str,
                    access_nonce: str, access_timestamp: str, bot_id: str) -> str:
    """
    复刻 hmac_signature.c: joyinside_cloud_signature。

    步骤:
      1. 键统一小写后按字典序排序: accesskeyid < accessnonce < accesstimestamp
         < accessversion < botid
      2. 拼成 "k1=v1&k2=v2&..." (accessversion 固定 V2)
      3. accessSign = HMAC-MD5(key=accessKeySecret, msg=拼接串) 的 32 位小写 hex
    """
    pairs = {
        "accesskeyid": access_key_id,
        "accessnonce": access_nonce,
        "accesstimestamp": access_timestamp,
        "accessversion": CLOUD_VERSION,
        "botid": bot_id,
    }
    joint = "&".join(f"{k}={pairs[k]}" for k in sorted(pairs))
    digest = hmac.new(access_key_secret.encode("utf-8"),
                      joint.encode("utf-8"), hashlib.md5).hexdigest()
    return joint, digest


def build_cloud_uri(access_key_id: str, access_key_secret: str, bot_id: str,
                    nonce: str | None = None, timestamp: str | None = None,
                    request_id: str | None = None) -> tuple[str, dict]:
    """
    复刻 ws_params.c: ws_generate_auth_params + generate_cloud_uri。

    返回 (完整 wss URL, 关键参数字典)。参数字典用于诊断展示。
    注意 interruptCleanAsrBuf=true 在固件里出现两次(头尾各一)，此处如实复刻。
    """
    nonce = nonce or uuid.uuid4().hex[:16]
    timestamp = timestamp or now_ms_str()
    request_id = request_id or gen_uuid()
    session_id = f"{request_id}-{timestamp}"

    joint, sign = cloud_signature(access_key_id, access_key_secret,
                                  nonce, timestamp, bot_id)

    params = (
        f"?interruptCleanAsrBuf=true&feature=AUDIO_BOOK_V2&needAudioBinary=true"
        f"&botId={bot_id}&sessionId={session_id}&requestId={request_id}"
        f"&accessKeyId={access_key_id}&accessTimestamp={timestamp}"
        f"&accessNonce={nonce}&accessVersion={CLOUD_VERSION}&accessSign={sign}"
        f"&interruptCleanAsrBuf=true"
    )
    uri = CLOUD_URI + params
    info = {
        "botId": bot_id, "sessionId": session_id, "requestId": request_id,
        "accessKeyId": access_key_id, "accessTimestamp": timestamp,
        "accessNonce": nonce, "accessSign": sign, "signJoint": joint,
    }
    return uri, info


# ─────────────────────────── JWT (deviceToken) ───────────────────────────

def calc_jwt(did: str, device_token: str) -> str:
    """
    复刻 jwt.c: xiot_jwt_calculation。

    header  = {"typ":"JWT","alg":"HS256"}
    payload = {"did":"<did>","timestamp": <sec>}   (注意 timestamp 前有空格, 与 C 一致)
    sig     = HMAC-SHA256(key=device_token, msg="<h_b64>.<p_b64>")
    jwt     = h_b64.p_b64.sig_b64   (均 base64url 无填充)
    """
    header = '{"typ":"JWT","alg":"HS256"}'
    payload = '{"did":"%s","timestamp": %d}' % (did, now_sec())
    h_b64 = _b64url_nopad(header.encode("utf-8"))
    p_b64 = _b64url_nopad(payload.encode("utf-8"))
    signing_input = f"{h_b64}.{p_b64}"
    sig = hmac.new(device_token.encode("utf-8"),
                   signing_input.encode("utf-8"), hashlib.sha256).digest()
    return f"{signing_input}.{_b64url_nopad(sig)}"


# ─────────────────────────── 上行 JSON 报文构造 ───────────────────────────
# 全部对齐 audio_message.c，字段/顺序尽量一致。mid 单会话内保持不变。

def msg_chat_update(mid: str, did: str, bot_id: str, device_token: str,
                    input_codec: str = "pcm") -> str:
    """CLIENT_VOICE_CHAT_UPDATE —— 连上后发, 声明编解码能力 + MCP 设备信息。

    input_codec: 固件默认 opus(USE_OPUS_ENCODE=1)。本工具默认 pcm 以免依赖 opus 编码器,
    服务端两者都支持(固件里是编译开关)。output 固定 mp3。
    """
    jwt = calc_jwt(did, device_token)
    obj = {
        "mid": mid,
        "contentType": "EVENT",
        "content": {
            "eventType": "CLIENT_VOICE_CHAT_UPDATE",
            "eventData": {
                "audio": {
                    "binary": True,
                    "output": {"codec": "mp3", "frameSizeMs": "20",
                               "sampleRate": "16000", "enableOpusCbr": True},
                    "input": {"codec": input_codec, "sampleRate": "16000"},
                },
                "features": {
                    "mcp": {
                        "serverInfo": {
                            "label": "jd-iot",
                            "properties": {
                                "did": did, "botId": bot_id,
                                "deviceToken": f"Bearer {jwt}",
                            },
                        }
                    }
                },
            },
        },
    }
    return json.dumps(obj, ensure_ascii=False)


def msg_interrupt(mid: str) -> str:
    """CLIENT_INTERRUPT —— 打断云端当前 TTS/对话。"""
    return json.dumps({"mid": mid, "contentType": "EVENT",
                       "content": {"eventType": "CLIENT_INTERRUPT"}}, ensure_ascii=False)


def msg_audio_finish(mid: str) -> str:
    """CLIENT_AUDIO_FINISH —— 用户本轮说话结束。"""
    return json.dumps({"mid": mid, "contentType": "EVENT",
                       "content": {"eventType": "CLIENT_AUDIO_FINISH"}}, ensure_ascii=False)


def msg_text_input(mid: str, text: str) -> str:
    """TEXT 文本输入 —— 直接把文本喂给智能体(可用于文本触发有声书, 免走 ASR)。"""
    return json.dumps({"mid": mid, "contentType": "TEXT",
                       "content": {"input": text}}, ensure_ascii=False)


def msg_text_to_speech(mid: str, text: str) -> str:
    """CLIENT_INPUT_TEXT_TO_SPEECH —— 让云直接 TTS 播报(不经大模型)。"""
    return json.dumps({"mid": mid, "contentType": "EVENT",
                       "content": {"eventType": "CLIENT_INPUT_TEXT_TO_SPEECH",
                                   "eventData": {"text": text}}}, ensure_ascii=False)


def msg_ping(mid: str) -> str:
    """PING —— 通用心跳(对话态)。"""
    return json.dumps({"mid": mid, "contentType": "PING"}, ensure_ascii=False)


# ── 有声书上行 (AUDIO_BOOK), 全部必带 epoch 毫秒 t 字段 ──

def msg_book_play(mid: str, book_id: str, chapter_id: str) -> str:
    return json.dumps({"mid": mid, "t": now_ms_str(), "contentType": "AUDIO_BOOK",
                       "content": {"eventType": "AUDIO_BOOK_PLAY",
                                   "eventData": {"bookId": book_id, "chapterId": chapter_id}}},
                      ensure_ascii=False)


def msg_book_stop(mid: str, book_id: str, chapter_id: str, progress: int, finish: bool) -> str:
    return json.dumps({"mid": mid, "t": now_ms_str(), "contentType": "AUDIO_BOOK",
                       "content": {"eventType": "AUDIO_BOOK_STOP",
                                   "eventData": {"bookId": book_id, "chapterId": chapter_id,
                                                 "progress": progress, "finish": finish}}},
                      ensure_ascii=False)


def msg_book_ping(mid: str) -> str:
    """AUDIO_BOOK_PING —— 播放期 ≤2s 一次的心跳, 维持有声书会话。"""
    return json.dumps({"mid": mid, "t": now_ms_str(), "contentType": "AUDIO_BOOK",
                       "content": {"eventType": "AUDIO_BOOK_PING", "eventData": {}}},
                      ensure_ascii=False)


if __name__ == "__main__":
    # 自检: 打印一组样例, 便于人工比对固件日志
    uri, info = build_cloud_uri("AKID_demo", "SECRET_demo", "BOT_demo",
                                nonce="0123456789abcdef", timestamp="1700000000000",
                                request_id="11111111-1111-1111-1111-111111111111")
    print("SIGN JOINT:", info["signJoint"])
    print("SIGN      :", info["accessSign"])
    print("URI       :", uri)
    print("JWT       :", calc_jwt("did_demo", "token_demo"))
    print("CHAT_UPD  :", msg_chat_update("mid-1", "did_demo", "BOT_demo", "token_demo"))
