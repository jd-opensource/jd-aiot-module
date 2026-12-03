#pragma once

#include <QByteArray>
#include <QString>
#include <QtGlobal>

// JOYINSIDE 云端签名：HMAC-MD5 签名、MD5 十六进制、HS256 JWT，算法照 joyinside/crypto.py。
// 纯计算：不读文件、不打日志、不持有状态，任意线程可调用。
//
// 签名 ──► 键名转小写后按字典序拼 "k=v&k=v" ──► HMAC-MD5 ──► 32 位小写 hex
// JWT  ──► b64url(header).b64url(payload) ──► HMAC-SHA256 ──► 再拼 b64url(签名)，无 = 填充

namespace transport
{
// 签一次云端请求。参数说明：accessKeyId/accessKeySecret 是凭据；timestampMs 是毫秒时间戳文本；
// nonce 是随机串；botId 非空时签五键（WSS 用），为空时签四键（getToken 用）。
// 返回 32 位小写 hex；凭据为空返回空串。
QString joyinsideSign(const QString &accessKeyId, const QString &accessKeySecret,
                      const QString &timestampMs, const QString &nonce, const QString &botId);

// 算 32 位小写 MD5，用于 deviceId = "<sn>#<md5>"。
// 参数说明：data 是参与计算的字节。
// 返回 32 位小写 hex。
QString md5Hex(const QByteArray &data);

// 生成 HS256 JWT。参数说明：did 是设备号，deviceToken 当密钥，timestampSec 是秒级时间戳。
// 返回三段 base64url、不带 = 填充；密钥为空返回空串。
QString jwtHs256(const QString &did, const QString &deviceToken, qint64 timestampSec);
}
