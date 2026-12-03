#include "transport/joy_crypto.h"

#include <QCryptographicHash>
#include <QList>
#include <QMessageAuthenticationCode>
#include <QPair>
#include <QStringList>

#include <algorithm>

namespace transport
{
namespace
{
// base64url 编码，去掉末尾的 '=' 填充 (crypto.py:68-70)。
QByteArray base64Url(const QByteArray &data)
{
    return data.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
}

// JWT 头固定成这一串 (crypto.py:65)。
const QByteArray &jwtHeader()
{
    static const QByteArray header = QByteArrayLiteral("{\"typ\":\"JWT\",\"alg\":\"HS256\"}");
    return header;
}

// 拼 JWT 负载，冒号后的空格也要跟源码一致 (crypto.py:76)。
QByteArray jwtPayload(const QString &did, qint64 timestampSec)
{
    return QByteArrayLiteral("{\"did\":\"") + did.toUtf8()
        + QByteArrayLiteral("\",\"timestamp\": ") + QByteArray::number(timestampSec)
        + QByteArrayLiteral("}");
}

// 键名转小写后的排序比较。
bool isKeyBefore(const QPair<QString, QString> &left, const QPair<QString, QString> &right)
{
    return left.first < right.first;
}

// 把「键值对」拼成 "k=v&k=v"，键已经是小写。
QString joinPairs(const QList<QPair<QString, QString>> &pairs)
{
    QStringList parts;
    for (const QPair<QString, QString> &pair : pairs)
    {
        parts.append(pair.first + QLatin1Char('=') + pair.second);
    }
    return parts.join(QLatin1Char('&'));
}
}

// 功能：按源码规则签一次云端请求。
// 参数说明：见头文件；botId 为空时只签四键。
// 返回：32 位小写 hex；凭据为空返回空串。
QString joyinsideSign(const QString &accessKeyId, const QString &accessKeySecret,
                      const QString &timestampMs, const QString &nonce, const QString &botId)
{
    if (accessKeyId.isEmpty() || accessKeySecret.isEmpty())
    {
        return QString();
    }
    QList<QPair<QString, QString>> pairs;
    pairs.append(qMakePair(QStringLiteral("accesskeyid"), accessKeyId));
    pairs.append(qMakePair(QStringLiteral("accessnonce"), nonce));
    pairs.append(qMakePair(QStringLiteral("accesstimestamp"), timestampMs));
    pairs.append(qMakePair(QStringLiteral("accessversion"), QStringLiteral("V2")));
    if (!botId.isEmpty())
    {
        pairs.append(qMakePair(QStringLiteral("botid"), botId));
    }
    std::sort(pairs.begin(), pairs.end(), isKeyBefore);
    const QByteArray digest = QMessageAuthenticationCode::hash(
        joinPairs(pairs).toUtf8(), accessKeySecret.toUtf8(), QCryptographicHash::Md5);
    return QString::fromLatin1(digest.toHex());
}

// 功能：算 32 位小写 MD5。
// 参数说明：data 是参与计算的字节。
// 返回：32 位小写 hex。
QString md5Hex(const QByteArray &data)
{
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Md5).toHex());
}

// 功能：生成 HS256 JWT。
// 参数说明：did 设备号，deviceToken 密钥，timestampSec 秒级时间戳。
// 返回：三段 base64url，无 = 填充；密钥为空返回空串。
QString jwtHs256(const QString &did, const QString &deviceToken, qint64 timestampSec)
{
    if (deviceToken.isEmpty())
    {
        return QString();
    }
    const QByteArray signingInput = base64Url(jwtHeader()) + '.'
        + base64Url(jwtPayload(did, timestampSec));
    const QByteArray signature = QMessageAuthenticationCode::hash(
        signingInput, deviceToken.toUtf8(), QCryptographicHash::Sha256);
    return QString::fromLatin1(signingInput) + QLatin1Char('.')
        + QString::fromLatin1(base64Url(signature));
}
}
