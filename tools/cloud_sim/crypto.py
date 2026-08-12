# -*- coding: utf-8 -*-
"""
签名算法复刻 —— 对照固件源码逐行实现。

- joyinside_sign: HMAC-MD5, 五键小写排序 (ai_crypto.c:37)
- md5_hex:        MD5 -> 32 hex 小写 (deviceId = did#md5(did))
- jwt_hs256:      HS256 JWT, base64url 无填充 (joyinside_jwt.c:61)
"""

import hashlib
import hmac
import base64
import time


# ---------------------------------------------------------------------------
# JOYINSIDE 签名 (ai_crypto.c)
# ---------------------------------------------------------------------------
# 五个键, 固定顺序在源码里是 [accessVersion, accessTimestamp, accessNonce,
# accessKeyId, botId]; 签名时把键名转小写后字典序排序, 再拼 "k=v&k=v".
# bot_id 为 None 时只签前四键 (getToken 用); 非空时五键 (WSS 鉴权用).
_JOY_KEYS = ["accessVersion", "accessTimestamp", "accessNonce", "accessKeyId", "botId"]


def joyinside_sign(access_key_id, access_key_secret, timestamp, nonce, bot_id=None):
    """HMAC-MD5(accessKeySecret, 拼串) -> 32 hex 小写。

    timestamp/nonce 均为字符串。bot_id=None 走四键 (getToken), 否则五键 (WSS)。
    """
    values = {
        "accessVersion": "V2",
        "accessTimestamp": timestamp,
        "accessNonce": nonce,
        "accessKeyId": access_key_id,
    }
    if bot_id is not None:
        values["botId"] = bot_id

    keys = _JOY_KEYS[: len(values)]
    # 键名小写后字典序排序 (源码 qsort + strcasecmp, 这里用小写排序等价)
    lower_sorted = sorted(keys, key=lambda k: k.lower())
    parts = ["{}={}".format(k.lower(), values[k]) for k in lower_sorted]
    joint = "&".join(parts)

    digest = hmac.new(access_key_secret.encode("utf-8"),
                      joint.encode("utf-8"), hashlib.md5).hexdigest()
    return digest  # hmac.hexdigest() 已是小写


def md5_hex(s):
    """MD5 -> 32 hex 小写。用于 deviceId = "<did>#<md5(did)>"。"""
    if isinstance(s, str):
        s = s.encode("utf-8")
    return hashlib.md5(s).hexdigest()


# ---------------------------------------------------------------------------
# HS256 JWT (joyinside_jwt.c) —— 会话 init 可选带 deviceToken
# ---------------------------------------------------------------------------
# header = {"typ":"JWT","alg":"HS256"} (固定)
# payload = {"did":"<did>","timestamp": <sec>}
# 密钥 = device_token (字符串)
# 输出: b64url(header).b64url(payload).b64url(sig), 无 '=' 填充.

_JWT_HEADER = '{"typ":"JWT","alg":"HS256"}'


def _b64url(data):
    """base64url 编码, 去掉 '=' 填充 (对照 joyinside_jwt.c base64url_encode)。"""
    return base64.urlsafe_b64encode(data).rstrip(b"=").decode("ascii")


def jwt_hs256(did, device_token):
    """HS256 JWT -> str。device_token 为密钥。"""
    header_b64 = _b64url(_JWT_HEADER.encode("utf-8"))
    payload = '{"did":"%s","timestamp": %d}' % (did, int(time.time()))
    payload_b64 = _b64url(payload.encode("utf-8"))
    signing_input = "%s.%s" % (header_b64, payload_b64)
    sig = hmac.new(device_token.encode("utf-8"),
                   signing_input.encode("utf-8"), hashlib.sha256).digest()
    sig_b64 = _b64url(sig)
    return "%s.%s" % (signing_input, sig_b64)
