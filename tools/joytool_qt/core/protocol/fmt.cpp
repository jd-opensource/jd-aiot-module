#include "protocol/fmt.h"

#include <QLatin1Char>
#include <QStringList>

namespace protocol
{
namespace
{
// 一个字节的位数，按大端拼数值时用。
constexpr int kBitsPerByte = 8;
// 十六进制文本里一个字节占 2 个字符。
constexpr int kHexDigitsPerByte = 2;
// 可打印 ASCII 的下界，即空格。
constexpr int kFirstPrintableCode = 32;
// 可打印 ASCII 的上界，不含 DEL。
constexpr int kPrintableEndCode = 127;
// ASCII 与替换符的分界：小于它的字节原样保留。
constexpr int kAsciiLimit = 0x80;
// UTF-8 解码失败时用的替换符。
constexpr char16_t kReplacementChar = 0xFFFD;
// 录音测试回包固定 8 字节，长度不对就不按这个布局解。
constexpr int kAudioTestPayloadSize = 8;
// 录音测试回包里结果码的偏移。
constexpr int kAudioResultOffset = 0;
// 录音测试回包里使能位的偏移。
constexpr int kAudioEnabledOffset = 1;
// 录音测试回包里 IPv4 地址的起始偏移。
constexpr int kAudioIpOffset = 2;
// IPv4 地址占 4 个字节。
constexpr int kAudioIpOctetCount = 4;
// 录音测试回包里大端端口的偏移。
constexpr int kAudioPortOffset = 6;
// 单字节负载的长度。
constexpr int kOneByteLength = 1;
// 双字节负载的长度。
constexpr int kTwoByteLength = 2;
// 四字节负载的长度。
constexpr int kFourByteLength = 4;
// 状态码：成功。
constexpr quint8 kStatusOk = 0x00;
// 状态码：失败。
constexpr quint8 kStatusFail = 0xFF;
// 状态码：参数非法。
constexpr quint8 kStatusBadArgument = 0x01;
// 录音服务结果码：成功。
constexpr quint8 kAudioOk = 0x00;
// 录音服务结果码：参数非法。
constexpr quint8 kAudioBadArgument = 0x01;
// 录音服务结果码：设备忙。
constexpr quint8 kAudioBusy = 0x02;
// 录音服务结果码：设备没联网。
constexpr quint8 kAudioNoNetwork = 0x03;
// 录音服务结果码：启动失败。
constexpr quint8 kAudioStartFailed = 0x04;
// 录音服务结果码：收尾失败。
constexpr quint8 kAudioCleanupFailed = 0x05;

// 从 offset 起把 length 个字节按大端拼成无符号数，调用方保证字节够长。
quint32 bigEndianValue(const QByteArray &payload, int offset, int length)
{
    quint32 value = 0;
    for (int index = offset; index < offset + length; ++index)
    {
        value = (value << kBitsPerByte) | static_cast<quint8>(payload.at(index));
    }
    return value;
}

// 单个字节转成两位大写十六进制，不带前缀。
QString hexDigitsOf(quint8 code)
{
    const QString digits = QString::number(code, 16).toUpper().rightJustified(
        kHexDigitsPerByte, QLatin1Char('0'));
    return digits;
}

// 单个字节转成 "0xHH" 形式的大写十六进制。
QString formatHexByte(quint8 code)
{
    return QStringLiteral("0x") + hexDigitsOf(code);
}

// 负载转成空格分隔的大写十六进制，空负载得到空串。
QString formatHexWithSpaces(const QByteArray &payload)
{
    QStringList bytes;
    for (const char rawByte : payload)
    {
        bytes.append(hexDigitsOf(static_cast<quint8>(rawByte)));
    }
    return bytes.join(QLatin1Char(' '));
}

// 负载转成连在一起的大写十六进制，不带分隔符。
QString formatCompactHex(const QByteArray &payload)
{
    QString text;
    for (const char rawByte : payload)
    {
        text.append(hexDigitsOf(static_cast<quint8>(rawByte)));
    }
    return text;
}

// 按 ASCII 解成文本：高位字节换成替换符，与 Python 的 ascii/replace 解码一致。
QString asciiWithReplacement(const QByteArray &payload)
{
    QString text;
    text.reserve(payload.size());
    for (const char rawByte : payload)
    {
        const int byte = static_cast<quint8>(rawByte);
        if (byte < kAsciiLimit)
        {
            text.append(QChar(static_cast<char16_t>(byte)));
        }
        else
        {
            text.append(QChar(kReplacementChar));
        }
    }
    return text;
}

// 用双引号把 ASCII 文本包起来，高位字节在引号里显示成替换符。
QString quoteAsciiText(const QByteArray &payload)
{
    return QStringLiteral("\"%1\"").arg(asciiWithReplacement(payload));
}

// 负载是否全是可打印 ASCII，决定自动规则走文本还是十六进制。
bool isAllPrintablePayload(const QByteArray &payload)
{
    for (const char rawByte : payload)
    {
        const int byte = static_cast<quint8>(rawByte);
        if (byte < kFirstPrintableCode || byte >= kPrintableEndCode)
        {
            return false;
        }
    }
    return true;
}

// 状态码转名字：成功/失败/参数非法给可读名，其它给 "0xHH"。
QString formatStatusByte(quint8 code)
{
    if (code == kStatusOk)
    {
        return QStringLiteral("OK");
    }
    if (code == kStatusFail)
    {
        return QStringLiteral("FAIL");
    }
    if (code == kStatusBadArgument)
    {
        return QStringLiteral("BAD_ARG");
    }
    return formatHexByte(code);
}

// 录音服务结果码转名字，认不出给 "0xHH"。
QString formatAudioResult(quint8 code)
{
    switch (code)
    {
    case kAudioOk:
        return QStringLiteral("OK");
    case kAudioBadArgument:
        return QStringLiteral("BAD_ARG");
    case kAudioBusy:
        return QStringLiteral("BUSY");
    case kAudioNoNetwork:
        return QStringLiteral("NO_NETWORK");
    case kAudioStartFailed:
        return QStringLiteral("START_FAIL");
    case kAudioCleanupFailed:
        return QStringLiteral("CLEANUP_FAIL");
    default:
        break;
    }
    return formatHexByte(code);
}

// 8 字节录音测试回包转成 "result=…, enabled=…, ws=IP:端口"。
QString formatAudioTestPayload(const QByteArray &payload)
{
    const QString result = formatAudioResult(static_cast<quint8>(payload.at(kAudioResultOffset)));
    const QString enabled = QString::number(static_cast<quint8>(payload.at(kAudioEnabledOffset)));
    QStringList octets;
    for (int offset = kAudioIpOffset; offset < kAudioIpOffset + kAudioIpOctetCount; ++offset)
    {
        octets.append(QString::number(static_cast<quint8>(payload.at(offset))));
    }
    const QString ip = octets.join(QLatin1Char('.'));
    const QString port = QString::number(
        bigEndianValue(payload, kAudioPortOffset, kTwoByteLength));
    return QStringLiteral("result=%1, enabled=%2, ws=%3:%4").arg(result).arg(enabled).arg(ip).arg(port);
}

// 没声明类型或类型用不上时按自动规则转：全可打印给带引号文本，1/2/4 字节给数值，其它给十六进制。
QString formatPayloadAuto(const QByteArray &payload)
{
    if (!payload.isEmpty() && isAllPrintablePayload(payload))
    {
        return quoteAsciiText(payload);
    }
    const int size = payload.size();
    const bool isShortNumber = size == kOneByteLength || size == kTwoByteLength
        || size == kFourByteLength;
    if (isShortNumber)
    {
        const QString value = QString::number(bigEndianValue(payload, 0, size));
        return QStringLiteral("0x%1 (%2)").arg(formatCompactHex(payload)).arg(value);
    }
    return formatHexWithSpaces(payload);
}

// 按字节数把负载转成无符号十进制，负载不够长时退回自动规则。
QString formatUnsignedOrAuto(const QByteArray &payload, int byteCount)
{
    if (payload.size() < byteCount)
    {
        return formatPayloadAuto(payload);
    }
    return QString::number(bigEndianValue(payload, 0, byteCount));
}

// 类型对应的字节数：u8 取 1、u16 取 2、u32 取 4，其它类型不走这条路。
int byteCountOf(FmtKind kind)
{
    if (kind == FmtKind::U8)
    {
        return kOneByteLength;
    }
    if (kind == FmtKind::U16)
    {
        return kTwoByteLength;
    }
    return kFourByteLength;
}
}

// 把命令表 fmt 字段的文本转成枚举，空串或认不出的写法一律归 Auto。
// name 为命令表里的 fmt 文本；返回对应枚举，认不出时返回 FmtKind::Auto。
FmtKind fmtKindFromName(const QString &name)
{
    if (name == QStringLiteral("str"))
    {
        return FmtKind::Str;
    }
    if (name == QStringLiteral("u8"))
    {
        return FmtKind::U8;
    }
    if (name == QStringLiteral("u16"))
    {
        return FmtKind::U16;
    }
    if (name == QStringLiteral("u32"))
    {
        return FmtKind::U32;
    }
    if (name == QStringLiteral("status"))
    {
        return FmtKind::Status;
    }
    if (name == QStringLiteral("audio_test"))
    {
        return FmtKind::AudioTest;
    }
    if (name == QStringLiteral("raw"))
    {
        return FmtKind::Raw;
    }
    return FmtKind::Auto;
}

// 按类型把回包负载转成可读文本，长度不够该类型时退回自动规则。
// payload 为回包原始负载；kind 为命令表声明的类型。
// 返回可读文本，空负载在大多数类型下得到空串。
QString formatPayload(const QByteArray &payload, FmtKind kind)
{
    switch (kind)
    {
    case FmtKind::Str:
        return quoteAsciiText(payload);
    case FmtKind::U8:
    case FmtKind::U16:
    case FmtKind::U32:
        return formatUnsignedOrAuto(payload, byteCountOf(kind));
    case FmtKind::Status:
        if (payload.isEmpty())
        {
            return formatPayloadAuto(payload);
        }
        return formatStatusByte(static_cast<quint8>(payload.at(0)));
    case FmtKind::AudioTest:
        if (payload.size() != kAudioTestPayloadSize)
        {
            return formatPayloadAuto(payload);
        }
        return formatAudioTestPayload(payload);
    case FmtKind::Raw:
        return formatHexWithSpaces(payload);
    case FmtKind::Auto:
        break;
    }
    return formatPayloadAuto(payload);
}
}
