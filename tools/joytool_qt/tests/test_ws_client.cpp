#include "transport/ws_client.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTest>
#include <QUrlQuery>
#include <QVector>

#include "transport/joy_crypto.h"

namespace
{
// 日志探针里是否出现过这段文本。
bool logContains(const QSignalSpy &spy, const QString &text)
{
    for (const QList<QVariant> &args : spy)
    {
        if (args.at(1).toString().contains(text))
        {
            return true;
        }
    }
    return false;
}
}

// 假 HTTP：记下请求，测试自己决定什么时候回什么。
class FakeHttpTransport : public transport::HttpTransport
{
public:
    void post(quint64 requestId, const transport::HttpRequest &request) override
    {
        lastRequest = request;
        lastRequestId = requestId;
        requests.append(request);
    }

    // 回复最近一次请求。
    void respond(int statusCode, const QByteArray &body)
    {
        transport::HttpResponse response;
        response.statusCode = statusCode;
        response.body = body;
        emit responded(lastRequestId, response);
    }

    transport::HttpRequest lastRequest;         // 最近一次请求
    quint64 lastRequestId = 0;                  // 最近一次请求号
    QVector<transport::HttpRequest> requests;   // 全部请求，按顺序
};

// 假 WS：记下发出去的帧与地址，测试自己造事件。
class FakeWsTransport : public transport::WsTransport
{
public:
    void openUrl(const QUrl &url) override
    {
        openedUrl = url;
        openCount += 1;
    }

    void closeSocket() override
    {
        closeCount += 1;
        m_open = false;
    }

    bool isSocketOpen() const override
    {
        return m_open;
    }

    bool sendText(const QString &text) override
    {
        sentTexts.append(text);
        return m_open;
    }

    void sendPing() override
    {
        pingCount += 1;
    }

    void makeOpened()
    {
        m_open = true;
        emit opened();
    }

    void makeClosed(int code, const QString &reason)
    {
        m_open = false;
        emit closed(code, reason);
    }

    void makeText(const QString &text)
    {
        emit textReceived(text);
    }

    void makeBinary(const QByteArray &data)
    {
        emit binaryReceived(data);
    }

    void makeError(const QString &error)
    {
        emit errorOccurred(error);
    }

    QUrl openedUrl;              // 建链地址
    QVector<QString> sentTexts;  // 发出去的文本帧
    int pingCount = 0;           // 发过几次 ping
    int openCount = 0;           // 建过几次链
    int closeCount = 0;          // 主动关过几次

private:
    bool m_open = false;         // 假链路是否「已连上」
};

class TestWsClient : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void buildsGetTokenRequest();
    void rejectsMissingCredentials();
    void reportsTokenErrorCode();
    void reportsMissingAccessToken();
    void buildsRegisterRequest();
    void reportsRegisterStateError();
    void reportsMissingBotId();
    void buildsSignedWssUrl();
    void refusesWssWithoutBotId();
    void logsOpenAndSendsSessionFrame();
    void addsMcpFeatureWhenTokenPresent();
    void exposesHeartbeatParameters();
    void closesLinkWhenPongTimesOut();
    void wakesPendingCommandOnClose();
    void completesCommandOnReply();
    void refusesCommandWhenNotConnected();
    void dropsSendWhenDisconnected();
    void reportsBinaryFrameSummary();
    void reportsJsonParseFailure();
    void reportsConnectFailure();
    void reportsEventFrameSummary();

private:
    // 造一个装了假通道、凭据齐全的客户端。
    void prepareClient(transport::JoyCloudClient *client);
};

void TestWsClient::initTestCase()
{
    qRegisterMetaType<transport::HttpResponse>("transport::HttpResponse");
}

void TestWsClient::prepareClient(transport::JoyCloudClient *client)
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

// getToken 请求：地址、超时 10 秒、六个字段齐全且签名对得上 (FB-392)。
void TestWsClient::buildsGetTokenRequest()
{
    FakeHttpTransport http;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setHttpTransport(&http);

    client.fetchToken();
    QCOMPARE(http.requests.size(), 1);
    QCOMPARE(http.lastRequest.url.toString(),
             QStringLiteral("https://joyinside.jd.com/auth/getToken"));
    QCOMPARE(http.lastRequest.timeoutMs, 10000);

    const QJsonObject body = QJsonDocument::fromJson(http.lastRequest.body).object();
    QCOMPARE(body.keys(),
             (QStringList{QStringLiteral("accessKeyId"), QStringLiteral("accessNonce"),
                          QStringLiteral("accessSign"), QStringLiteral("accessTimestamp"),
                          QStringLiteral("accessVersion"), QStringLiteral("vendorId")}));
    QCOMPARE(body.value(QStringLiteral("accessVersion")).toString(), QStringLiteral("V2"));
    QCOMPARE(body.value(QStringLiteral("vendorId")).toString(), QStringLiteral("VENDOR1"));
    QCOMPARE(body.value(QStringLiteral("accessNonce")).toString().size(), 32);
    QCOMPARE(body.value(QStringLiteral("accessTimestamp")).toString().size(), 13);
    QCOMPARE(body.value(QStringLiteral("accessSign")).toString(),
             transport::joyinsideSign(body.value(QStringLiteral("accessKeyId")).toString(),
                                      QStringLiteral("S3CRET"),
                                      body.value(QStringLiteral("accessTimestamp")).toString(),
                                      body.value(QStringLiteral("accessNonce")).toString(),
                                      QString()));
}

// 凭据没填就直接失败，不发请求 (FB-392)。
void TestWsClient::rejectsMissingCredentials()
{
    FakeHttpTransport http;
    transport::JoyCloudClient client;
    client.setHttpTransport(&http);
    QSignalSpy failedSpy(&client, &transport::JoyCloudClient::tokenFailed);

    client.fetchToken();
    QCOMPARE(http.requests.size(), 0);
    QCOMPARE(failedSpy.count(), 1);
    QCOMPARE(failedSpy.at(0).at(0).toString(), QStringLiteral("accessKeyID/Secret 未填"));
}

// 回包 code 非 0：文案照源码拼 code 与 msg。
void TestWsClient::reportsTokenErrorCode()
{
    FakeHttpTransport http;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setHttpTransport(&http);
    QSignalSpy failedSpy(&client, &transport::JoyCloudClient::tokenFailed);

    client.fetchToken();
    http.respond(200, QByteArrayLiteral("{\"code\":1,\"msg\":\"bad sign\"}"));
    QCOMPARE(failedSpy.count(), 1);
    QCOMPARE(failedSpy.at(0).at(0).toString(),
             QStringLiteral("getToken code=1 msg=bad sign"));
}

// 回包 code 0 却没带 accessToken。
void TestWsClient::reportsMissingAccessToken()
{
    FakeHttpTransport http;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setHttpTransport(&http);
    QSignalSpy failedSpy(&client, &transport::JoyCloudClient::tokenFailed);

    client.fetchToken();
    http.respond(200, QByteArrayLiteral("{\"code\":0}"));
    QCOMPARE(failedSpy.at(0).at(0).toString(), QStringLiteral("getToken 缺 accessToken"));
}

// register 请求：地址、Bearer 头、deviceId = sn#md5、字段与源码一致 (FB-393)。
void TestWsClient::buildsRegisterRequest()
{
    FakeHttpTransport http;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setHttpTransport(&http);
    QSignalSpy tokenSpy(&client, &transport::JoyCloudClient::tokenReady);

    client.fetchToken();
    http.respond(200, QByteArrayLiteral("{\"code\":0,\"accessToken\":\"TOK\"}"));
    QCOMPARE(http.requests.size(), 2);
    QCOMPARE(http.lastRequest.url.toString(),
             QStringLiteral("https://joyinside.jd.com/device/register"));
    QCOMPARE(http.lastRequest.timeoutMs, 10000);
    QCOMPARE(http.lastRequest.headers.first().second, QStringLiteral("Bearer TOK"));
    QCOMPARE(http.lastRequest.headers.last().second,
             QStringLiteral("application/json; charset=utf-8"));

    const QJsonObject body = QJsonDocument::fromJson(http.lastRequest.body).object();
    QCOMPARE(body.value(QStringLiteral("deviceId")).toString(),
             QStringLiteral("010203040506#2f22af9cb71469c8cd7ade2d5f9d69db"));
    QCOMPARE(body.value(QStringLiteral("appId")).toString(), QStringLiteral("APP1"));
    QCOMPARE(body.value(QStringLiteral("type")).toString(), QStringLiteral("PHYSICAL_ROBOT"));
    QCOMPARE(body.value(QStringLiteral("vendorId")).toString(), QStringLiteral("VENDOR1"));
    QCOMPARE(body.value(QStringLiteral("name")).toString(), QStringLiteral("JD_AIoT"));
    QCOMPARE(body.value(QStringLiteral("resourceAuthedList")).toArray().first().toString(),
             QStringLiteral("WANG_YI_CLOUD"));

    http.respond(200, QByteArrayLiteral("{\"state\":\"SUCCESS\",\"data\":\"BOT99\"}"));
    QCOMPARE(tokenSpy.count(), 1);
    QCOMPARE(tokenSpy.at(0).at(0).toString(), QStringLiteral("TOK"));
    QCOMPARE(tokenSpy.at(0).at(1).toString(), QStringLiteral("BOT99"));
    QCOMPARE(client.credentials().botId, QStringLiteral("BOT99"));
}

// register 回包 state 不是 SUCCESS。
void TestWsClient::reportsRegisterStateError()
{
    FakeHttpTransport http;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setHttpTransport(&http);
    QSignalSpy failedSpy(&client, &transport::JoyCloudClient::tokenFailed);

    client.fetchToken();
    http.respond(200, QByteArrayLiteral("{\"code\":0,\"accessToken\":\"TOK\"}"));
    http.respond(200, QByteArrayLiteral("{\"state\":\"FAILED\"}"));
    QCOMPARE(failedSpy.at(0).at(0).toString(), QStringLiteral("register state=FAILED"));
}

// register 回包 data 不是非空字符串。
void TestWsClient::reportsMissingBotId()
{
    FakeHttpTransport http;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setHttpTransport(&http);
    QSignalSpy failedSpy(&client, &transport::JoyCloudClient::tokenFailed);

    client.fetchToken();
    http.respond(200, QByteArrayLiteral("{\"code\":0,\"accessToken\":\"TOK\"}"));
    http.respond(200, QByteArrayLiteral("{\"state\":\"SUCCESS\",\"data\":\"\"}"));
    QCOMPARE(failedSpy.at(0).at(0).toString(), QStringLiteral("register 缺 botId"));
}

// WSS 地址：固定参数齐全、版本 V2、签名能用同一套算法复算 (FB-396、FB-401)。
void TestWsClient::buildsSignedWssUrl()
{
    FakeHttpTransport http;
    FakeWsTransport ws;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setHttpTransport(&http);
    client.setWsTransport(&ws);

    client.connectWss();
    QCOMPARE(ws.openCount, 1);
    QCOMPARE(ws.openedUrl.host(), QStringLiteral("joyinside.jd.com"));
    QCOMPARE(ws.openedUrl.path(), QStringLiteral("/soulmate/voiceCall/v4"));

    const QUrlQuery query(ws.openedUrl);
    QCOMPARE(query.queryItemValue(QStringLiteral("interruptCleanAsrBuf")), QStringLiteral("true"));
    QCOMPARE(query.queryItemValue(QStringLiteral("feature")), QStringLiteral("AUDIO_BOOK_V2"));
    QCOMPARE(query.queryItemValue(QStringLiteral("accessVersion")), QStringLiteral("V2"));
    QCOMPARE(query.queryItemValue(QStringLiteral("botId")),
             QStringLiteral("0123456789abcdef0123456789abcdef"));
    const QString requestId = query.queryItemValue(QStringLiteral("requestId"));
    const QString sessionId = query.queryItemValue(QStringLiteral("sessionId"));
    QCOMPARE(sessionId, requestId + QLatin1Char('-')
                 + query.queryItemValue(QStringLiteral("accessTimestamp")));
    QCOMPARE(query.queryItemValue(QStringLiteral("accessSign")),
             transport::joyinsideSign(query.queryItemValue(QStringLiteral("accessKeyId")),
                                      QStringLiteral("S3CRET"),
                                      query.queryItemValue(QStringLiteral("accessTimestamp")),
                                      query.queryItemValue(QStringLiteral("accessNonce")),
                                      query.queryItemValue(QStringLiteral("botId"))));
}

// 没有 botId 时不建链，只记一条「建连失败」。
void TestWsClient::refusesWssWithoutBotId()
{
    FakeWsTransport ws;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setWsTransport(&ws);
    QSignalSpy logSpy(&client, &transport::JoyCloudClient::logLine);

    transport::JoyCredentials credentials = client.credentials();
    credentials.botId.clear();
    client.setCredentials(credentials);
    client.connectWss();
    QCOMPARE(ws.openCount, 0);
    QVERIFY(logContains(logSpy, QStringLiteral("建连失败: WS 凭据不全 (accessKey/botId)")));
}

// 连上后先记 "WebSocket connected"，再自动发会话开始帧 (FB-397、FB-398)。
void TestWsClient::logsOpenAndSendsSessionFrame()
{
    FakeWsTransport ws;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setWsTransport(&ws);
    QSignalSpy logSpy(&client, &transport::JoyCloudClient::logLine);
    QSignalSpy stateSpy(&client, &transport::JoyCloudClient::connectionChanged);

    client.connectWss();
    ws.makeOpened();
    QVERIFY(client.isConnected());
    QCOMPARE(stateSpy.at(0).at(0).toBool(), true);
    QVERIFY(logContains(logSpy, QStringLiteral("WebSocket connected")));
    QCOMPARE(ws.sentTexts.size(), 1);

    const QJsonObject frame = QJsonDocument::fromJson(ws.sentTexts.first().toUtf8()).object();
    QCOMPARE(frame.value(QStringLiteral("contentType")).toString(), QStringLiteral("EVENT"));
    QCOMPARE(frame.value(QStringLiteral("mid")).toString().size(), 32);
    const QJsonObject content = frame.value(QStringLiteral("content")).toObject();
    QCOMPARE(content.value(QStringLiteral("eventType")).toString(),
             QStringLiteral("CLIENT_VOICE_CHAT_UPDATE"));
    const QJsonObject audio = content.value(QStringLiteral("eventData")).toObject()
                                  .value(QStringLiteral("audio")).toObject();
    QCOMPARE(audio.value(QStringLiteral("binary")).toBool(), true);
    QCOMPARE(audio.value(QStringLiteral("output")).toObject()
                 .value(QStringLiteral("sampleRate")).toString(), QStringLiteral("16000"));
    QCOMPARE(audio.value(QStringLiteral("input")).toObject()
                 .value(QStringLiteral("codec")).toString(), QStringLiteral("opus"));
}

// deviceToken 非空时会话帧带 features.mcp（JWT 用 Bearer 前缀）(FB-399、FB-400)。
void TestWsClient::addsMcpFeatureWhenTokenPresent()
{
    FakeWsTransport ws;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setWsTransport(&ws);
    transport::JoyCredentials credentials = client.credentials();
    credentials.deviceToken = QStringLiteral("TOKEN-SECRET");
    client.setCredentials(credentials);

    client.connectWss();
    ws.makeOpened();
    const QJsonObject frame = QJsonDocument::fromJson(ws.sentTexts.first().toUtf8()).object();
    const QJsonObject features = frame.value(QStringLiteral("content")).toObject()
                                     .value(QStringLiteral("eventData")).toObject()
                                     .value(QStringLiteral("features")).toObject();
    const QJsonObject serverInfo = features.value(QStringLiteral("mcp")).toObject()
                                       .value(QStringLiteral("serverInfo")).toObject();
    QCOMPARE(serverInfo.value(QStringLiteral("label")).toString(), QStringLiteral("jd-iot"));
    const QJsonObject properties = serverInfo.value(QStringLiteral("properties")).toObject();
    QCOMPARE(properties.value(QStringLiteral("did")).toString(), QStringLiteral("010203040506"));
    QVERIFY(properties.value(QStringLiteral("deviceToken")).toString()
                .startsWith(QStringLiteral("Bearer ")));
}

// 心跳参数就是源码的 15 秒 / 10 秒，连上后心跳在跑 (FB-397)。
void TestWsClient::exposesHeartbeatParameters()
{
    FakeWsTransport ws;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setWsTransport(&ws);
    QCOMPARE(client.pingIntervalMs(), 15000);
    QCOMPARE(client.pingTimeoutMs(), 10000);
    QVERIFY(!client.heartbeatRunning());

    client.connectWss();
    ws.makeOpened();
    QVERIFY(client.heartbeatRunning());
    ws.makeClosed(1000, QString());
    QVERIFY(!client.heartbeatRunning());
}

// pong 超时按断线处理：记一条 WebSocket error 并关链路。
void TestWsClient::closesLinkWhenPongTimesOut()
{
    FakeWsTransport ws;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setWsTransport(&ws);
    client.setHeartbeatTiming(20, 30);
    QSignalSpy logSpy(&client, &transport::JoyCloudClient::logLine);

    client.connectWss();
    ws.makeOpened();
    QTRY_VERIFY_WITH_TIMEOUT(ws.closeCount >= 1, 5000);
    QVERIFY(logContains(logSpy, QStringLiteral("WebSocket error: ping timeout")));
}

// 断线时把等待回包的命令唤醒为失败，文案是「WebSocket 已断开」(FB-039)。
void TestWsClient::wakesPendingCommandOnClose()
{
    FakeWsTransport ws;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setWsTransport(&ws);
    QSignalSpy commandSpy(&client, &transport::JoyCloudClient::commandFinished);

    client.connectWss();
    ws.makeOpened();
    const quint64 requestId = client.sendCommand(QStringLiteral("configure"));
    QVERIFY(requestId > 0);
    ws.makeClosed(1001, QStringLiteral("bye"));

    QCOMPARE(commandSpy.count(), 1);
    QCOMPARE(commandSpy.at(0).at(0).toULongLong(), requestId);
    QCOMPARE(commandSpy.at(0).at(1).toBool(), false);
    QCOMPARE(commandSpy.at(0).at(2).toString(), QStringLiteral("WebSocket 已断开"));
}

// 命令回包带同一个 request_id 且 ok 为真时按成功结束 (FB-033)。
void TestWsClient::completesCommandOnReply()
{
    FakeWsTransport ws;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setWsTransport(&ws);
    QSignalSpy commandSpy(&client, &transport::JoyCloudClient::commandFinished);

    client.connectWss();
    ws.makeOpened();
    const quint64 requestId = client.sendCommand(QStringLiteral("configure"));
    const QJsonObject sent = QJsonDocument::fromJson(ws.sentTexts.last().toUtf8()).object();
    const QByteArray reply = QByteArrayLiteral("{\"request_id\":\"")
        + sent.value(QStringLiteral("request_id")).toString().toUtf8()
        + QByteArrayLiteral("\",\"ok\":true}");
    ws.makeText(QString::fromUtf8(reply));

    QCOMPARE(commandSpy.count(), 1);
    QCOMPARE(commandSpy.at(0).at(0).toULongLong(), requestId);
    QCOMPARE(commandSpy.at(0).at(1).toBool(), true);
}

// 未连接时发命令：直接失败，文案照源码。
void TestWsClient::refusesCommandWhenNotConnected()
{
    FakeWsTransport ws;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setWsTransport(&ws);
    QSignalSpy commandSpy(&client, &transport::JoyCloudClient::commandFinished);

    QCOMPARE(client.sendCommand(QStringLiteral("configure")), quint64(0));
    QCOMPARE(commandSpy.count(), 1);
    QCOMPARE(commandSpy.at(0).at(1).toBool(), false);
    QCOMPARE(commandSpy.at(0).at(2).toString(), QStringLiteral("WebSocket 未连接"));
    QVERIFY(ws.sentTexts.isEmpty());
}

// 断线后上行帧被丢弃，只记一条「未连接, 丢弃发送」(FB-403)。
void TestWsClient::dropsSendWhenDisconnected()
{
    FakeWsTransport ws;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setWsTransport(&ws);
    QSignalSpy logSpy(&client, &transport::JoyCloudClient::logLine);

    client.connectWss();
    ws.makeOpened();
    ws.makeClosed(1000, QString());
    QVERIFY(!client.sessionBegin());
    QVERIFY(logContains(logSpy, QStringLiteral("未连接, 丢弃发送")));
}

// 下行二进制帧按 TTS mp3 摘要上报 (joyinside_client.py:250-258)。
void TestWsClient::reportsBinaryFrameSummary()
{
    FakeWsTransport ws;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setWsTransport(&ws);
    QSignalSpy frameSpy(&client, &transport::JoyCloudClient::rxFrame);

    client.connectWss();
    ws.makeOpened();
    ws.makeBinary(QByteArray(1024, '\x01'));
    QCOMPARE(frameSpy.count(), 1);
    QCOMPARE(frameSpy.at(0).at(0).toString(), QStringLiteral("BINARY"));
    QCOMPARE(frameSpy.at(0).at(1).toString(), QStringLiteral("TTS mp3 1024 bytes"));
}

// 文本不是 JSON 时记 W 日志，不中断接收。
void TestWsClient::reportsJsonParseFailure()
{
    FakeWsTransport ws;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setWsTransport(&ws);
    QSignalSpy logSpy(&client, &transport::JoyCloudClient::logLine);

    client.connectWss();
    ws.makeOpened();
    ws.makeText(QStringLiteral("{"));
    QVERIFY(logContains(logSpy, QStringLiteral("JSON 解析失败")));
    QVERIFY(client.isConnected());
}

// EVENT 下行帧摘要就是 eventType (joyinside_client.py:426-431)。
void TestWsClient::reportsEventFrameSummary()
{
    FakeWsTransport ws;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setWsTransport(&ws);
    QSignalSpy frameSpy(&client, &transport::JoyCloudClient::rxFrame);

    client.connectWss();
    ws.makeOpened();
    ws.makeText(QStringLiteral(
        "{\"contentType\":\"EVENT\",\"content\":{\"eventType\":"
        "\"SERVER_VOICE_CHAT_UPDATED\"}}"));
    QCOMPARE(frameSpy.count(), 1);
    QCOMPARE(frameSpy.at(0).at(0).toString(), QStringLiteral("EVENT"));
    QCOMPARE(frameSpy.at(0).at(1).toString(), QStringLiteral("SERVER_VOICE_CHAT_UPDATED"));
}

// 建链阶段异常按源码的 "WSS 异常" 记一条 E 日志 (joyinside_client.py:228-229)。
void TestWsClient::reportsConnectFailure()
{
    FakeWsTransport ws;
    transport::JoyCloudClient client;
    prepareClient(&client);
    client.setWsTransport(&ws);
    QSignalSpy logSpy(&client, &transport::JoyCloudClient::logLine);

    client.connectWss();
    ws.makeError(QStringLiteral("name resolution failed"));
    QVERIFY(logContains(logSpy, QStringLiteral("WSS 异常: name resolution failed")));
    QVERIFY(!client.isConnected());
}

QTEST_GUILESS_MAIN(TestWsClient)
#include "test_ws_client.moc"
