#include "protocol/at.h"

#include <QLatin1Char>
#include <QList>
#include <QRegularExpression>

#include <optional>

namespace protocol
{
namespace
{
// AT 帧签名: 魔数 41 54 + 版本 00 01，四字节全对才当候选帧头。
constexpr int kAtHeaderSize = 8;
// 整帧固定开销: 帧头 8 字节 + 末尾 1 字节校验和。
constexpr int kAtFrameOverhead = 9;
// 命令字在帧里的偏移。
constexpr int kAtCommandIdOffset = 4;
// 负载长度在帧里的偏移。
constexpr int kAtPayloadLengthOffset = 6;
// 单帧负载上限: 超过它的候选帧头不可信，与 Python 的 512 一致。
constexpr int kAtMaxPayloadLength = 512;
// 十六进制文本里一个字节占 2 个字符。
constexpr int kHexDigitsPerByte = 2;
// 旧 joyinside 行的前缀长度: "[I][" 共 4 个字符。
constexpr int kBracketLevelPrefixLength = 4;
// 新 joyinside 行的前缀长度: "I [" 共 3 个字符。
constexpr int kLooseLevelPrefixLength = 3;
// ESP_LOG 行最短形式: "I (1)" 共 5 个字符。
constexpr int kEspLevelMinLength = 5;
// ESP_LOG 行里数字串的起始下标。
constexpr int kEspDigitsStart = 3;
// 字节位宽，用来把低 8 位截出来。
constexpr int kBitsPerByte = 8;
// 低 8 位掩码。
constexpr int kByteMask = 0xFF;

// 终端颜色码模式: ESC [ 数字或分号... m，与 Python 的 _ANSI_RE 同一个写法。
const QRegularExpression &ansiColorPattern()
{
    static const QRegularExpression pattern(QStringLiteral("\x1B\\[[0-9;]*m"));
    return pattern;
}

// 帧签名的原始字节，供 indexOf/startsWith 反复使用。
const QByteArray &atSignature()
{
    static const QByteArray signature = QByteArray::fromHex("41540001");
    return signature;
}

// 从 offset 处按大端读 2 字节，调用方保证 offset+1 在范围内。
quint16 readBigEndian16At(const QByteArray &data, int offset)
{
    const int high = static_cast<quint8>(data.at(offset));
    const int low = static_cast<quint8>(data.at(offset + 1));
    return static_cast<quint16>((high << kBitsPerByte) | low);
}

// 按大端往 out 末尾追加 2 字节。
void appendBigEndian16(QByteArray &out, quint16 value)
{
    out.append(static_cast<char>((value >> kBitsPerByte) & kByteMask));
    out.append(static_cast<char>(value & kByteMask));
}

// 全帧字节求和取低 8 位: 命令帧与回包帧都用它当校验和。
quint8 checksumOf(const QByteArray &data)
{
    int sum = 0;
    for (const char rawByte : data)
    {
        sum += static_cast<quint8>(rawByte);
    }
    return static_cast<quint8>(sum & kByteMask);
}

// 单个字符是否是十六进制数字(大小写都算)。
bool isHexDigit(QChar ch)
{
    const ushort code = ch.unicode();
    const bool isDigit = code >= '0' && code <= '9';
    const bool isLower = code >= 'a' && code <= 'f';
    const bool isUpper = code >= 'A' && code <= 'F';
    return isDigit || isLower || isUpper;
}

// 整串是否都是十六进制数字。
bool isHexDigitsOnly(const QString &compact)
{
    for (const QChar ch : compact)
    {
        if (!isHexDigit(ch))
        {
            return false;
        }
    }
    return true;
}

// 去掉空白与逗号后把文本当十六进制字节读；空串、奇数位或含非法字符时返回空串。
QByteArray compactHexText(const QString &text)
{
    QString compact;
    for (const QChar ch : text)
    {
        if (ch.isSpace() || ch == QLatin1Char(','))
        {
            continue;
        }
        compact.append(ch);
    }
    const bool evenLength = compact.size() % kHexDigitsPerByte == 0;
    if (compact.isEmpty() || !evenLength || !isHexDigitsOnly(compact))
    {
        return QByteArray();
    }
    return QByteArray::fromHex(compact.toLatin1());
}

// 日志等级字母只有大写 V/D/I/W/E 五个。
bool isLevelLetter(QChar ch)
{
    const ushort code = ch.unicode();
    return code == 'V' || code == 'D' || code == 'I' || code == 'W' || code == 'E';
}

// 旧 joyinside 行: "[I][" 开头，等级字母夹在两层方括号里。
bool startsWithBracketLevel(const QString &line)
{
    return line.size() >= kBracketLevelPrefixLength
        && line.at(0) == QLatin1Char('[')
        && isLevelLetter(line.at(1))
        && line.at(2) == QLatin1Char(']')
        && line.at(3) == QLatin1Char('[');
}

// 新 joyinside 行: "I [" 开头，等级字母后跟空格与左方括号。
bool startsWithLooseLevel(const QString &line)
{
    return line.size() >= kLooseLevelPrefixLength
        && isLevelLetter(line.at(0))
        && line.at(1) == QLatin1Char(' ')
        && line.at(2) == QLatin1Char('[');
}

// ESP_LOG 行: "I (" 后面至少一位数字再跟右圆括号。
bool startsWithEspLevel(const QString &line)
{
    const bool hasPrefix = line.size() >= kEspLevelMinLength && isLevelLetter(line.at(0));
    if (!hasPrefix || line.at(1) != QLatin1Char(' ') || line.at(2) != QLatin1Char('('))
    {
        return false;
    }
    int index = kEspDigitsStart;
    while (index < line.size() && line.at(index).isDigit())
    {
        ++index;
    }
    return index > kEspDigitsStart && index < line.size() && line.at(index) == QLatin1Char(')');
}

// 把一行原始字节解成文本: UTF-8 坏字节换成替换符、去掉行尾全部 \r、去掉颜色码。
QString decodeTextLine(const QByteArray &raw)
{
    QString text = QString::fromUtf8(raw);
    while (text.endsWith(QLatin1Char('\r')))
    {
        text.chop(1);
    }
    text.remove(ansiColorPattern());
    return text;
}

// 把一行字节包成文本事件。
AtEvent makeTextEvent(const QByteArray &raw)
{
    AtEvent event;
    event.kind = AtEventKind::TextLine;
    event.text = decodeTextLine(raw);
    return event;
}

// 把一整帧字节包成回包事件。
AtEvent makeFrameEvent(const QByteArray &raw)
{
    AtEvent event;
    event.kind = AtEventKind::Frame;
    event.frame = parseAtFrame(raw);
    return event;
}

// 把 chunk 里每个 \n 结尾的整行落成文本事件，返回末尾还没遇到 \n 的残行。
QByteArray takeTextLines(const QByteArray &chunk, QVector<AtEvent> &events)
{
    if (chunk.isEmpty())
    {
        return QByteArray();
    }
    const QList<QByteArray> parts = chunk.split('\n');
    for (int index = 0; index + 1 < parts.size(); ++index)
    {
        events.append(makeTextEvent(parts.at(index)));
    }
    return parts.last();
}

// 候选帧头的三种结局。
enum class CandidateResult
{
    NotAFrame,
    Incomplete,
    Complete
};

// 试一下 buffer 下标 index 处的候选帧头，判定与 Python 的三重检查逐条对应。
CandidateResult inspectCandidate(const QByteArray &buffer, int index, AtFrameSearch &search)
{
    const int payloadLength = readBigEndian16At(buffer, index + kAtPayloadLengthOffset);
    if (payloadLength > kAtMaxPayloadLength)
    {
        return CandidateResult::NotAFrame;
    }
    const int totalLength = kAtFrameOverhead + payloadLength;
    if (index + totalLength > buffer.size())
    {
        search.index = index;
        search.totalLength = totalLength;
        return CandidateResult::Incomplete;
    }
    const quint8 received = static_cast<quint8>(buffer.at(index + totalLength - 1));
    if (checksumOf(buffer.mid(index, totalLength - 1)) != received)
    {
        return CandidateResult::NotAFrame;
    }
    search.index = index;
    search.totalLength = totalLength;
    search.complete = true;
    return CandidateResult::Complete;
}

// 处理一轮解复用: 帧前文本先落成行，再抠出这一帧。
// 返回 true 表示刚抠掉一帧，缓冲区里可能还有帧，调用方继续下一轮。
bool advanceDemux(QByteArray &buffer, QVector<AtEvent> &events)
{
    const AtFrameSearch search = findAtFrame(buffer);
    if (search.index < 0)
    {
        buffer = takeTextLines(buffer, events);
        return false;
    }
    const QByteArray residual = takeTextLines(buffer.left(search.index), events);
    if (!search.complete)
    {
        buffer = residual + buffer.mid(search.index);
        return false;
    }
    events.append(makeFrameEvent(buffer.mid(search.index, search.totalLength)));
    buffer = residual + buffer.mid(search.index + search.totalLength);
    return true;
}
}

// 从一行日志开头取等级字母；认不出统一记 RAW。
// line 为已解成文本的一行日志；返回单字母 V/D/I/W/E 或 "RAW"，不修改入参。
QString parseLevel(const QString &line)
{
    if (startsWithBracketLevel(line))
    {
        return line.mid(1, 1);
    }
    if (startsWithLooseLevel(line))
    {
        return line.mid(0, 1);
    }
    if (startsWithEspLevel(line))
    {
        return line.mid(0, 1);
    }
    return QStringLiteral("RAW");
}

// 从命令表的 data 文本取请求命令字，规则与 Python 的 _req_aid_of 一致。
// data 为命令表里这条命令的发送数据文本；isHex 为真时按十六进制解释。
// 返回请求命令字；非 HEX、文本非法、不足 8 字节或前四字节不是 41 54 00 01 时返回空。
std::optional<quint16> requestAidOf(const QString &data, bool isHex)
{
    if (!isHex)
    {
        return std::nullopt;
    }
    const QByteArray bytes = compactHexText(data);
    if (bytes.size() < kAtHeaderSize || !bytes.startsWith(atSignature()))
    {
        return std::nullopt;
    }
    return readBigEndian16At(bytes, kAtCommandIdOffset);
}

// 按 Python 的 AT 帧格式组一帧，供发命令与回包应答使用。
// commandId 为命令字；payload 为负载字节，可为空。
// 返回整帧字节: 41 54 00 01 + 命令字 + 负载长度 + 负载 + 全帧字节和低 8 位。
QByteArray buildAtFrame(quint16 commandId, const QByteArray &payload)
{
    QByteArray frame;
    frame.reserve(kAtFrameOverhead + payload.size());
    frame.append(static_cast<char>(0x41));
    frame.append(static_cast<char>(0x54));
    frame.append(static_cast<char>(0x00));
    frame.append(static_cast<char>(0x01));
    appendBigEndian16(frame, commandId);
    appendBigEndian16(frame, static_cast<quint16>(payload.size()));
    frame.append(payload);
    frame.append(static_cast<char>(checksumOf(frame)));
    return frame;
}

// 把一整帧拆成命令字、负载与原始字节，供上层按命令字分派。
// frame 必须是 findAtFrame 判定为完整的一整帧；不足 8 字节时返回全空字段。
// 返回拆好的字段，raw 原样带回这一帧所有字节(含校验和)。
AtFrame parseAtFrame(const QByteArray &frame)
{
    AtFrame parsed;
    if (frame.size() < kAtHeaderSize)
    {
        return parsed;
    }
    parsed.commandId = readBigEndian16At(frame, kAtCommandIdOffset);
    const int payloadLength = readBigEndian16At(frame, kAtPayloadLengthOffset);
    parsed.payload = frame.mid(kAtHeaderSize, payloadLength);
    parsed.raw = frame;
    return parsed;
}

// 在缓冲区里找第一个可信 AT 帧: 帧头对、长度不超 512、校验和对，三条全过才算。
// buffer 为当前累计字节，允许前面夹着文本或垃圾字节。
// 返回搜索结论: index<0 表示没有可信帧头；complete=false 表示帧头可信但字节还没到齐。
AtFrameSearch findAtFrame(const QByteArray &buffer)
{
    AtFrameSearch search;
    int index = buffer.indexOf(atSignature());
    while (index >= 0 && index + kAtHeaderSize <= buffer.size())
    {
        const CandidateResult result = inspectCandidate(buffer, index, search);
        if (result == CandidateResult::Complete)
        {
            return search;
        }
        if (result == CandidateResult::Incomplete)
        {
            return search;
        }
        index = buffer.indexOf(atSignature(), index + 1);
    }
    search.index = -1;
    search.totalLength = 0;
    return search;
}

// 把新到的字节接到缓冲里，切出所有能确定的文本行与完整帧。
// bytes 为本次读到的原始字节，长度任意；切出的东西先堆在内部，等 takeEvents 取走。无返回值。
void AtStreamSplitter::append(const QByteArray &bytes)
{
    m_buffer.append(bytes);
    bool hasMoreFrames = true;
    while (hasMoreFrames)
    {
        hasMoreFrames = advanceDemux(m_buffer, m_events);
    }
}

// 取走目前已切出的全部事件，顺序与字节到达顺序一致。
// 无参数；返回事件列表，并把内部事件队列清空，没凑整的字节继续留在缓冲里。
QVector<AtEvent> AtStreamSplitter::takeEvents()
{
    QVector<AtEvent> events = m_events;
    m_events.clear();
    return events;
}

// 返回缓冲里还没凑成整行或整帧的字节数，供上层判断是否有半帧挂着。无参数。
int AtStreamSplitter::pendingByteCount() const
{
    return m_buffer.size();
}

// 丢掉缓冲里的残余字节与还没取走的事件，断开串口时用。无参数、无返回值。
void AtStreamSplitter::clear()
{
    m_buffer.clear();
    m_events.clear();
}
}
