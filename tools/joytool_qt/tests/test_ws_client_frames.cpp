#include "transport/ws_client.h"

#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTest>
#include <QUrl>
#include <QVector>

namespace
{
// 假 WS：记下发出去的文本帧，测试自己造事件。
class FakeWsTransport : public transport::WsTransport
{
public:
    void openUrl(const QUrl &url) override
    {
        openedUrl = url;
    }

    void closeSocket() override
    {
        m_open = false;
    }

    bool isSocketOpen() const override
    {
        return m_open;
    }

    bool sendText(const QString &text) override
    {
        if (failNextSends > 0)
        {
            failNextSends -= 1;
            return false;
        }
        if (!m_open || failSend)
        {
            return false;
        }
        sentTexts.append(text);
        return true;
    }

    void sendPing() override
    {
    }

    // 让假链路进入「已连上」并通知客户端。
    void makeOpened()
    {
        m_open = true;
        emit opened();
    }

    // 造一条下行二进制帧。
    void makeBinary(const QByteArray &data)
    {
        emit binaryReceived(data);
    }

    QUrl openedUrl;              // 建链地址
    QVector<QString> sentTexts;  // 发出去的文本帧，按顺序
    bool failSend = false;       // true 时 sendText 一律失败
    int failNextSends = 0;       // 接下来这么多次 sendText 强制失败

private:
    bool m_open = false;         // 假链路是否「已连上」
};

// 解析一条发出去的帧。
QJsonObject parseFrame(const QString &text)
{
    return QJsonDocument::fromJson(text.toUtf8()).object();
}

// 某条日志文本出现过几次。
int logCount(const QSignalSpy &spy, const QString &text)
{
    int count = 0;
    for (const QList<QVariant> &args : spy)
    {
        if (args.at(1).toString() == text)
        {
            count += 1;
        }
    }
    return count;
}
}

class TestWsClientFrames : public QObject
{
    Q_OBJECT

private slots:
    void refusesFramesWithoutSessionMid();
    void bookFramesSkipMidCheck();
    void interruptResultFollowsSecondFrame();
    void sendsInterruptPair();
    void sendsTextToSpeechFrame();
    void sendsTextChatFrame();
    void updatesVoiceConfigFields();
    void skipsEmptyVoiceConfigFields();
    void sendsTtsSynthesisWithOptionalFields();
    void sendsTtsSynthesisWithoutOptionalFields();
    void playsBook();
    void stopsBook();
    void pingsBook();
    void forwardsBinaryBytes();
    void reportsSendFailure();

private:
    void prepareClient(transport::JoyCloudClient *client);
};

// 装一份齐全凭据；链路还没连。
void TestWsClientFrames::prepareClient(transport::JoyCloudClient *client)
{
    transport::JoyCredentials credentials;
    credentials.accessKeyId = QStringLiteral("AKID123");
    credentials.accessKeySecret = QStringLiteral("S3CRET");
    credentials.appId = QStringLiteral("APP1");
    credentials.vendorId = QStringLiteral("VENDOR1");
    credentials.sn = QStringLiteral("010203040506");
    credentials.botId = QStringLiteral("0123456789abcdef0123456789abcdef");
    client->setCredentials(credentials);
}

// 需要 mid 的 5 条：没有会话 mid 时不发，各记一条 W 日志 (joyinside_client.py:325-327)。
void TestWsClientFrames::refusesFramesWithoutSessionMid()
{
    FakeWsTransport ws;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setWsTransport(&ws);
    QSignalSpy logSpy(&client, &transport::JoyCloudClient::logLine);

    QVERIFY(!client.sendTextToSpeech(QStringLiteral("你好")));
    QVERIFY(!client.sendTextChat(QStringLiteral("你好")));
    QVERIFY(!client.updateVoiceConfig(24000, 1.0, 1.0, QStringLiteral("v1"), QStringLiteral("r1")));
    QVERIFY(!client.sendTtsSynthesis(QStringLiteral("你好"), std::nullopt, QString()));
    QVERIFY(!client.bookPlay(QStringLiteral("B1"), QStringLiteral("C1")));
    QVERIFY(ws.sentTexts.isEmpty());
    QCOMPARE(logCount(logSpy, QStringLiteral("无 session mid, 先开始会话")), 5);
}

// 不需要 mid 的 3 条：源码不查 mid，直接走到发送路径，不再记「无 session mid」(joyinside_client.py:315-320、401-415)。
// 没连上时仍在 sendJsonObject 那一层被拦下，所以这里断言的是「没被 mid 拦」而不是「帧已发出」。
void TestWsClientFrames::bookFramesSkipMidCheck()
{
    FakeWsTransport ws;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setWsTransport(&ws);
    QSignalSpy logSpy(&client, &transport::JoyCloudClient::logLine);

    QVERIFY(!client.bookStop(QStringLiteral("B1"), QStringLiteral("C1"), 3, false));
    QVERIFY(!client.bookPing());
    QVERIFY(!client.sendInterrupt());
    QCOMPARE(logCount(logSpy, QStringLiteral("无 session mid, 先开始会话")), 0);
    // 中断两条帧、bookStop、bookPing 各一次，四次都落到「未连接, 丢弃发送」。
    QCOMPARE(logCount(logSpy, QStringLiteral("未连接, 丢弃发送")), 4);
    QVERIFY(ws.sentTexts.isEmpty());
}

// 中断的返回值只看第二条：第一条失败不影响结果 (joyinside_client.py:319-320)。
void TestWsClientFrames::interruptResultFollowsSecondFrame()
{
    FakeWsTransport ws;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setWsTransport(&ws);
    client.connectWss();
    ws.makeOpened();
    ws.failNextSends = 1;

    QVERIFY(client.sendInterrupt());
    QCOMPARE(ws.sentTexts.size(), 2);
    const QJsonObject content = parseFrame(ws.sentTexts.last())
                                    .value(QStringLiteral("content")).toObject();
    QCOMPARE(content.value(QStringLiteral("eventType")).toString(),
             QStringLiteral("CLIENT_INTERRUPT"));
}

// 中断先 AUDIO_FINISH 再 INTERRUPT，两条都带当前 mid 且没有 eventData (joyinside_client.py:315-320)。
void TestWsClientFrames::sendsInterruptPair()
{
    FakeWsTransport ws;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setWsTransport(&ws);
    client.connectWss();
    ws.makeOpened();
    const QString mid = client.sessionMid();

    QVERIFY(client.sendInterrupt());
    QCOMPARE(ws.sentTexts.size(), 3);
    const QJsonObject finishFrame = parseFrame(ws.sentTexts.at(1));
    QCOMPARE(finishFrame.value(QStringLiteral("mid")).toString(), mid);
    QCOMPARE(finishFrame.value(QStringLiteral("contentType")).toString(), QStringLiteral("EVENT"));
    const QJsonObject finishContent = finishFrame.value(QStringLiteral("content")).toObject();
    QCOMPARE(finishContent.value(QStringLiteral("eventType")).toString(),
             QStringLiteral("CLIENT_AUDIO_FINISH"));
    QVERIFY(!finishContent.contains(QStringLiteral("eventData")));
    const QJsonObject interruptContent = parseFrame(ws.sentTexts.at(2))
                                            .value(QStringLiteral("content")).toObject();
    QCOMPARE(interruptContent.value(QStringLiteral("eventType")).toString(),
             QStringLiteral("CLIENT_INTERRUPT"));
}

// 朗读请求：EVENT/CLIENT_INPUT_TEXT_TO_SPEECH，eventData.text，用当前 mid (joyinside_client.py:322-331)。
void TestWsClientFrames::sendsTextToSpeechFrame()
{
    FakeWsTransport ws;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setWsTransport(&ws);
    client.connectWss();
    ws.makeOpened();

    QVERIFY(client.sendTextToSpeech(QStringLiteral("床前明月光")));
    const QJsonObject frame = parseFrame(ws.sentTexts.last());
    QCOMPARE(frame.value(QStringLiteral("mid")).toString(), client.sessionMid());
    QCOMPARE(frame.value(QStringLiteral("contentType")).toString(), QStringLiteral("EVENT"));
    const QJsonObject content = frame.value(QStringLiteral("content")).toObject();
    QCOMPARE(content.value(QStringLiteral("eventType")).toString(),
             QStringLiteral("CLIENT_INPUT_TEXT_TO_SPEECH"));
    QCOMPARE(content.value(QStringLiteral("eventData")).toObject()
                 .value(QStringLiteral("text")).toString(), QStringLiteral("床前明月光"));
}

// 文字对话：contentType=TEXT、content.input，mid 是新随机 32 hex (joyinside_client.py:333-342)。
void TestWsClientFrames::sendsTextChatFrame()
{
    FakeWsTransport ws;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setWsTransport(&ws);
    client.connectWss();
    ws.makeOpened();
    const QString sessionMid = client.sessionMid();

    QVERIFY(client.sendTextChat(QStringLiteral("讲个笑话")));
    const QJsonObject frame = parseFrame(ws.sentTexts.last());
    QCOMPARE(frame.value(QStringLiteral("contentType")).toString(), QStringLiteral("TEXT"));
    const QString mid = frame.value(QStringLiteral("mid")).toString();
    QCOMPARE(mid.size(), 32);
    QVERIFY(mid != sessionMid);
    QCOMPARE(frame.value(QStringLiteral("content")).toObject()
                 .value(QStringLiteral("input")).toString(), QStringLiteral("讲个笑话"));
}

// 语音配置：sampleRate 走字符串、音色三字段是浮点/字符串、roleCode 进 chat (joyinside_client.py:344-370)。
void TestWsClientFrames::updatesVoiceConfigFields()
{
    FakeWsTransport ws;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setWsTransport(&ws);
    client.connectWss();
    ws.makeOpened();

    QVERIFY(client.updateVoiceConfig(24000, 1.5, 0.8, QStringLiteral("timbre7"),
                                     QStringLiteral("roleA")));
    const QJsonObject frame = parseFrame(ws.sentTexts.last());
    QCOMPARE(frame.value(QStringLiteral("mid")).toString(), client.sessionMid());
    const QJsonObject content = frame.value(QStringLiteral("content")).toObject();
    QCOMPARE(content.value(QStringLiteral("eventType")).toString(),
             QStringLiteral("CLIENT_VOICE_CHAT_UPDATE"));
    const QJsonObject eventData = content.value(QStringLiteral("eventData")).toObject();
    const QJsonObject output = eventData.value(QStringLiteral("audio")).toObject()
                                   .value(QStringLiteral("output")).toObject();
    QCOMPARE(output.value(QStringLiteral("codec")).toString(), QStringLiteral("mp3"));
    QCOMPARE(output.value(QStringLiteral("sampleRate")).toString(), QStringLiteral("24000"));
    QVERIFY(output.value(QStringLiteral("sampleRate")).isString());
    const QJsonObject timbre = eventData.value(QStringLiteral("audio")).toObject()
                                   .value(QStringLiteral("timbre")).toObject();
    QCOMPARE(timbre.value(QStringLiteral("voiceSpeed")).toDouble(), 1.5);
    QVERIFY(timbre.value(QStringLiteral("voiceSpeed")).isDouble());
    QCOMPARE(timbre.value(QStringLiteral("voiceVolume")).toDouble(), 0.8);
    QCOMPARE(timbre.value(QStringLiteral("voiceId")).toString(), QStringLiteral("timbre7"));
    QCOMPARE(eventData.value(QStringLiteral("chat")).toObject()
                 .value(QStringLiteral("roleCode")).toString(), QStringLiteral("roleA"));
}

// 传 0 与空串表示不传该字段：没有 sampleRate、timbre、chat，只留 codec (joyinside_client.py:352-366)。
void TestWsClientFrames::skipsEmptyVoiceConfigFields()
{
    FakeWsTransport ws;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setWsTransport(&ws);
    client.connectWss();
    ws.makeOpened();

    QVERIFY(client.updateVoiceConfig(0, 0.0, 0.0, QString(), QString()));
    const QJsonObject content = parseFrame(ws.sentTexts.last())
                                    .value(QStringLiteral("content")).toObject();
    const QJsonObject eventData = content.value(QStringLiteral("eventData")).toObject();
    const QJsonObject audio = eventData.value(QStringLiteral("audio")).toObject();
    const QJsonObject output = audio.value(QStringLiteral("output")).toObject();
    QCOMPARE(output.value(QStringLiteral("codec")).toString(), QStringLiteral("mp3"));
    QVERIFY(!output.contains(QStringLiteral("sampleRate")));
    QVERIFY(!audio.contains(QStringLiteral("timbre")));
    QVERIFY(!eventData.contains(QStringLiteral("chat")));
}

// 合成语音：pitch 与 emotion 都传，mid 是新随机 32 hex (joyinside_client.py:372-387)。
void TestWsClientFrames::sendsTtsSynthesisWithOptionalFields()
{
    FakeWsTransport ws;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setWsTransport(&ws);
    client.connectWss();
    ws.makeOpened();

    QVERIFY(client.sendTtsSynthesis(QStringLiteral("早上好"), 2.5, QStringLiteral("3")));
    const QJsonObject frame = parseFrame(ws.sentTexts.last());
    QCOMPARE(frame.value(QStringLiteral("mid")).toString().size(), 32);
    QVERIFY(frame.value(QStringLiteral("mid")).toString() != client.sessionMid());
    const QJsonObject content = frame.value(QStringLiteral("content")).toObject();
    QCOMPARE(content.value(QStringLiteral("eventType")).toString(),
             QStringLiteral("CLIENT_INPUT_TEXT_TO_SPEECH"));
    const QJsonObject eventData = content.value(QStringLiteral("eventData")).toObject();
    QCOMPARE(eventData.value(QStringLiteral("text")).toString(), QStringLiteral("早上好"));
    QCOMPARE(eventData.value(QStringLiteral("pitch")).toDouble(), 2.5);
    QCOMPARE(eventData.value(QStringLiteral("emotion")).toString(), QStringLiteral("3"));
}

// 合成语音：pitch 为空、emotion 为空时这两个键不出现。
void TestWsClientFrames::sendsTtsSynthesisWithoutOptionalFields()
{
    FakeWsTransport ws;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setWsTransport(&ws);
    client.connectWss();
    ws.makeOpened();

    QVERIFY(client.sendTtsSynthesis(QStringLiteral("早上好"), std::nullopt, QString()));
    const QJsonObject eventData = parseFrame(ws.sentTexts.last())
                                      .value(QStringLiteral("content")).toObject()
                                      .value(QStringLiteral("eventData")).toObject();
    QCOMPARE(eventData.value(QStringLiteral("text")).toString(), QStringLiteral("早上好"));
    QVERIFY(!eventData.contains(QStringLiteral("pitch")));
    QVERIFY(!eventData.contains(QStringLiteral("emotion")));
}

// 有声书播放：AUDIO_BOOK、13 位毫秒时间戳 t、当前 mid (joyinside_client.py:389-399)。
void TestWsClientFrames::playsBook()
{
    FakeWsTransport ws;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setWsTransport(&ws);
    client.connectWss();
    ws.makeOpened();
    const qint64 before = QDateTime::currentMSecsSinceEpoch();

    QVERIFY(client.bookPlay(QStringLiteral("B001"), QStringLiteral("C002")));
    const QJsonObject frame = parseFrame(ws.sentTexts.last());
    QCOMPARE(frame.value(QStringLiteral("mid")).toString(), client.sessionMid());
    QCOMPARE(frame.value(QStringLiteral("contentType")).toString(), QStringLiteral("AUDIO_BOOK"));
    const QRegularExpression digits(QStringLiteral("^\\d{13}$"));
    const QString timestamp = frame.value(QStringLiteral("t")).toString();
    QVERIFY(digits.match(timestamp).hasMatch());
    QVERIFY(timestamp.toLongLong() >= before);
    const QJsonObject content = frame.value(QStringLiteral("content")).toObject();
    QCOMPARE(content.value(QStringLiteral("eventType")).toString(),
             QStringLiteral("AUDIO_BOOK_PLAY"));
    const QJsonObject eventData = content.value(QStringLiteral("eventData")).toObject();
    QCOMPARE(eventData.value(QStringLiteral("bookId")).toString(), QStringLiteral("B001"));
    QCOMPARE(eventData.value(QStringLiteral("chapterId")).toString(), QStringLiteral("C002"));
}

// 有声书停止：带 progress 与 finish，是数字与布尔 (joyinside_client.py:401-409)。
void TestWsClientFrames::stopsBook()
{
    FakeWsTransport ws;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setWsTransport(&ws);
    client.connectWss();
    ws.makeOpened();

    QVERIFY(client.bookStop(QStringLiteral("B001"), QStringLiteral("C002"), 42, true));
    const QJsonObject frame = parseFrame(ws.sentTexts.last());
    QCOMPARE(frame.value(QStringLiteral("mid")).toString(), client.sessionMid());
    QCOMPARE(frame.value(QStringLiteral("contentType")).toString(), QStringLiteral("AUDIO_BOOK"));
    QVERIFY(frame.contains(QStringLiteral("t")));
    const QJsonObject content = frame.value(QStringLiteral("content")).toObject();
    QCOMPARE(content.value(QStringLiteral("eventType")).toString(),
             QStringLiteral("AUDIO_BOOK_STOP"));
    const QJsonObject eventData = content.value(QStringLiteral("eventData")).toObject();
    QCOMPARE(eventData.value(QStringLiteral("progress")).toInt(), 42);
    QCOMPARE(eventData.value(QStringLiteral("finish")).toBool(), true);
}

// 有声书心跳：AUDIO_BOOK_PING，eventData 是空对象 (joyinside_client.py:411-415)。
void TestWsClientFrames::pingsBook()
{
    FakeWsTransport ws;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setWsTransport(&ws);
    client.connectWss();
    ws.makeOpened();

    QVERIFY(client.bookPing());
    const QJsonObject frame = parseFrame(ws.sentTexts.last());
    QCOMPARE(frame.value(QStringLiteral("contentType")).toString(), QStringLiteral("AUDIO_BOOK"));
    const QJsonObject content = frame.value(QStringLiteral("content")).toObject();
    QCOMPARE(content.value(QStringLiteral("eventType")).toString(),
             QStringLiteral("AUDIO_BOOK_PING"));
    QCOMPARE(content.keys(),
             (QStringList{QStringLiteral("eventData"), QStringLiteral("eventType")}));
    QVERIFY(content.value(QStringLiteral("eventData")).toObject().isEmpty());
}

// 下行二进制帧：原始字节与摘要两条信号都要给 (joyinside_client.py:250-258)。
void TestWsClientFrames::forwardsBinaryBytes()
{
    FakeWsTransport ws;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setWsTransport(&ws);
    QSignalSpy binarySpy(&client, &transport::JoyCloudClient::binaryReceived);
    QSignalSpy frameSpy(&client, &transport::JoyCloudClient::rxFrame);

    client.connectWss();
    ws.makeOpened();
    const QByteArray payload = QByteArray::fromHex("fff3c4c00001");
    ws.makeBinary(payload);

    QCOMPARE(binarySpy.count(), 1);
    QCOMPARE(binarySpy.at(0).at(0).toByteArray(), payload);
    QCOMPARE(frameSpy.count(), 1);
    QCOMPARE(frameSpy.at(0).at(0).toString(), QStringLiteral("BINARY"));
}

// 底层拒绝发送：方法返回 false，界面据此报错。
void TestWsClientFrames::reportsSendFailure()
{
    FakeWsTransport ws;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setWsTransport(&ws);
    client.connectWss();
    ws.makeOpened();
    ws.failSend = true;

    QVERIFY(!client.bookPlay(QStringLiteral("B001"), QStringLiteral("C002")));
    QVERIFY(!client.sendInterrupt());
}

QTEST_GUILESS_MAIN(TestWsClientFrames)
#include "test_ws_client_frames.moc"
