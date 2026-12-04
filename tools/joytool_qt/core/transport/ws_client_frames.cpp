#include "transport/ws_client.h"

#include <QDateTime>
#include <QJsonObject>
#include <QRandomGenerator>

// 会话内上行帧：8 条 send*/book* 的组帧与发送，从 ws_client.cpp 拆出以守住单文件 800 行。
//
// sendInterrupt ──► AUDIO_FINISH + INTERRUPT ──► 只看第二条结果
// 其余 5 条 ─[有 session mid]─► EVENT/TEXT 帧 ──► sendJsonObject
// bookStop/bookPing ──────────► AUDIO_BOOK 帧 + t ──► sendJsonObject
//
// 与 Python 的 mid 检查一一对应：send_text_to_speech / send_text_chat / update_voice_config /
// send_tts_synthesis / book_play 查 mid；send_interrupt / book_stop / book_ping 不查
// (joyinside_client.py:315-415)。

namespace transport
{
namespace
{
// 会话 mid 是 16 随机字节 → 32 个 hex 字符，与 ws_client.cpp 的 randomHex 同一算法。
// 那套工具只在 ws_client.cpp 里可见，任务不许新开公共头，所以这里各留一份。
constexpr int kMidBytes = 16;
// 随机字节的取值上界，bounded 的上界是开区间，0x100 刚好取满一个字节。
constexpr int kRandomByteLimit = 0x100;

// 生成一条新 mid：文字对话与语音合成每条都要新的。
QString randomMidHex()
{
    QByteArray bytes(kMidBytes, '\0');
    for (int index = 0; index < kMidBytes; ++index)
    {
        bytes[index] = static_cast<char>(QRandomGenerator::system()->bounded(kRandomByteLimit));
    }
    return QString::fromLatin1(bytes.toHex());
}

// 有声书三帧的毫秒时间戳文本 (joyinside_client.py:36-38)。
QString bookTimestampText()
{
    return QString::number(QDateTime::currentMSecsSinceEpoch());
}

// 拼 EVENT 与 AUDIO_BOOK 帧的 content：eventType 加 eventData。
QJsonObject eventContent(const QString &eventType, const QJsonObject &eventData)
{
    QJsonObject content;
    content[QStringLiteral("eventType")] = eventType;
    content[QStringLiteral("eventData")] = eventData;
    return content;
}

// 拼只带 eventType 的 content：中断那两条帧本身没有 eventData (joyinside_client.py:317-320)。
QJsonObject eventOnlyContent(const QString &eventType)
{
    QJsonObject content;
    content[QStringLiteral("eventType")] = eventType;
    return content;
}
}

// 功能：确认会话 mid 还在；不在就按源码记一条 W 日志。
// 参数说明：无。
// 返回：true 表示能发。
bool JoyCloudClient::requireSessionMid()
{
    if (!m_mid.isEmpty())
    {
        return true;
    }
    emit logLine(QStringLiteral("W"), QStringLiteral("无 session mid, 先开始会话"));
    return false;
}

// 功能：拼一条上行帧并发出：mid、contentType、content 必备，timestamp 非空时加顶层 t。
// 参数说明：mid 会话号；contentType 帧类型；content 帧体；timestamp 毫秒时间戳文本。
// 返回：true 表示已交给 WS 实现。
bool JoyCloudClient::sendMidFrame(const QString &mid, const QString &contentType,
                                  const QJsonObject &content, const QString &timestamp)
{
    QJsonObject object;
    object[QStringLiteral("mid")] = mid;
    if (!timestamp.isEmpty())
    {
        object[QStringLiteral("t")] = timestamp;
    }
    object[QStringLiteral("contentType")] = contentType;
    object[QStringLiteral("content")] = content;
    return sendJsonObject(object);
}

// 功能：拼 timbre 节点，0.0 与空串表示不传该字段 (joyinside_client.py:355-361)。
// 参数说明：voiceSpeed 语速；voiceVolume 音量；voiceId 音色号。
// 返回：timbre 对象；三样都没传时是空对象。
QJsonObject JoyCloudClient::voiceTimbre(double voiceSpeed, double voiceVolume,
                                        const QString &voiceId)
{
    QJsonObject timbre;
    if (voiceSpeed != 0.0)
    {
        timbre[QStringLiteral("voiceSpeed")] = voiceSpeed;
    }
    if (voiceVolume != 0.0)
    {
        timbre[QStringLiteral("voiceVolume")] = voiceVolume;
    }
    if (!voiceId.isEmpty())
    {
        timbre[QStringLiteral("voiceId")] = voiceId;
    }
    return timbre;
}

// 功能：中断：先发 CLIENT_AUDIO_FINISH 清缓存，再发 CLIENT_INTERRUPT (joyinside_client.py:315-320)。
// 参数说明：无。
// 返回：第二条帧的发送结果；源码 send_interrupt 同样只返回这一条的结果。
bool JoyCloudClient::sendInterrupt()
{
    // 源码不查 mid：没开始会话时 mid 就是空串，照样把两条帧发出去。
    sendMidFrame(m_mid, QStringLiteral("EVENT"),
                 eventOnlyContent(QStringLiteral("CLIENT_AUDIO_FINISH")));
    return sendMidFrame(m_mid, QStringLiteral("EVENT"),
                        eventOnlyContent(QStringLiteral("CLIENT_INTERRUPT")));
}

// 功能：请求音频合成（只朗读文本，不触发对话），用当前会话 mid (joyinside_client.py:322-331)。
// 参数说明：text 要朗读的文本。
// 返回：true 表示已发出。
bool JoyCloudClient::sendTextToSpeech(const QString &text)
{
    if (!requireSessionMid())
    {
        return false;
    }
    QJsonObject eventData;
    eventData[QStringLiteral("text")] = text;
    return sendMidFrame(m_mid, QStringLiteral("EVENT"),
                        eventContent(QStringLiteral("CLIENT_INPUT_TEXT_TO_SPEECH"), eventData));
}

// 功能：发文字对话：contentType=TEXT、content.input，每条用新随机 mid (joyinside_client.py:333-342)。
// 参数说明：text 对话内容。
// 返回：true 表示已发出。
bool JoyCloudClient::sendTextChat(const QString &text)
{
    if (!requireSessionMid())
    {
        return false;
    }
    QJsonObject content;
    content[QStringLiteral("input")] = text;
    return sendMidFrame(randomMidHex(), QStringLiteral("TEXT"), content);
}

// 功能：更新语音对话配置 (joyinside_client.py:344-370)，0/0.0/空表示不传该字段。
// 参数说明：sampleRate 采样率；voiceSpeed 语速；voiceVolume 音量；voiceId 音色号；
//          roleCode 角色码。
// 返回：true 表示已发出。
bool JoyCloudClient::updateVoiceConfig(int sampleRate, double voiceSpeed, double voiceVolume,
                                       const QString &voiceId, const QString &roleCode)
{
    if (!requireSessionMid())
    {
        return false;
    }
    QJsonObject output;
    output[QStringLiteral("codec")] = QStringLiteral("mp3");
    if (sampleRate != 0)
    {
        output[QStringLiteral("sampleRate")] = QString::number(sampleRate);
    }
    QJsonObject audio;
    audio[QStringLiteral("output")] = output;
    const QJsonObject timbre = voiceTimbre(voiceSpeed, voiceVolume, voiceId);
    if (!timbre.isEmpty())
    {
        audio[QStringLiteral("timbre")] = timbre;
    }
    QJsonObject eventData;
    eventData[QStringLiteral("audio")] = audio;
    if (!roleCode.isEmpty())
    {
        QJsonObject chat;
        chat[QStringLiteral("roleCode")] = roleCode;
        eventData[QStringLiteral("chat")] = chat;
    }
    return sendMidFrame(m_mid, QStringLiteral("EVENT"),
                        eventContent(QStringLiteral("CLIENT_VOICE_CHAT_UPDATE"), eventData));
}

// 功能：请求合成语音 (joyinside_client.py:372-387)：pitch 有值才传，emotion 非空才传。
// 参数说明：text 合成文本；pitch 音高，可选；emotion 情感编号。
// 返回：true 表示已发出。
bool JoyCloudClient::sendTtsSynthesis(const QString &text, const std::optional<double> &pitch,
                                      const QString &emotion)
{
    if (!requireSessionMid())
    {
        return false;
    }
    QJsonObject eventData;
    eventData[QStringLiteral("text")] = text;
    if (pitch.has_value())
    {
        eventData[QStringLiteral("pitch")] = *pitch;
    }
    if (!emotion.isEmpty())
    {
        eventData[QStringLiteral("emotion")] = emotion;
    }
    return sendMidFrame(randomMidHex(), QStringLiteral("EVENT"),
                        eventContent(QStringLiteral("CLIENT_INPUT_TEXT_TO_SPEECH"), eventData));
}

// 功能：有声书播放 (joyinside_client.py:389-399)，带毫秒时间戳与当前 mid。
// 参数说明：bookId 书号；chapterId 章节号。
// 返回：true 表示已发出。
bool JoyCloudClient::bookPlay(const QString &bookId, const QString &chapterId)
{
    if (!requireSessionMid())
    {
        return false;
    }
    QJsonObject eventData;
    eventData[QStringLiteral("bookId")] = bookId;
    eventData[QStringLiteral("chapterId")] = chapterId;
    return sendMidFrame(m_mid, QStringLiteral("AUDIO_BOOK"),
                        eventContent(QStringLiteral("AUDIO_BOOK_PLAY"), eventData),
                        bookTimestampText());
}

// 功能：有声书停止 (joyinside_client.py:401-409)，带播放进度与是否播完；源码不查 mid。
// 参数说明：bookId 书号；chapterId 章节号；progress 进度；finish 是否已播完。
// 返回：true 表示已发出。
bool JoyCloudClient::bookStop(const QString &bookId, const QString &chapterId, int progress,
                              bool finish)
{
    QJsonObject eventData;
    eventData[QStringLiteral("bookId")] = bookId;
    eventData[QStringLiteral("chapterId")] = chapterId;
    eventData[QStringLiteral("progress")] = progress;
    eventData[QStringLiteral("finish")] = finish;
    return sendMidFrame(m_mid, QStringLiteral("AUDIO_BOOK"),
                        eventContent(QStringLiteral("AUDIO_BOOK_STOP"), eventData),
                        bookTimestampText());
}

// 功能：有声书心跳 (joyinside_client.py:411-415)，eventData 是空对象；源码不查 mid。
// 参数说明：无。
// 返回：true 表示已发出。
bool JoyCloudClient::bookPing()
{
    return sendMidFrame(m_mid, QStringLiteral("AUDIO_BOOK"),
                        eventContent(QStringLiteral("AUDIO_BOOK_PING"), QJsonObject()),
                        bookTimestampText());
}
}
