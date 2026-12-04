#include "transport/ws_client.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QRandomGenerator>
#include <QUrlQuery>

#include "transport/joy_crypto.h"
#include "transport/joy_json.h"

namespace transport
{
namespace
{
// 三个固定地址与版本号 (joyinside_client.py:25-28)。
const QString &getTokenUrl()
{
    static const QString url = QStringLiteral("https://joyinside.jd.com/auth/getToken");
    return url;
}

const QString &deviceRegisterUrl()
{
    static const QString url = QStringLiteral("https://joyinside.jd.com/device/register");
    return url;
}

const QString &wssBaseUrl()
{
    static const QString url = QStringLiteral("wss://joyinside.jd.com/soulmate/voiceCall/v4");
    return url;
}

const QString &wsVersion()
{
    static const QString version = QStringLiteral("V2");
    return version;
}

// getToken/register 的 HTTP 超时 (joyinside_client.py:113 timeout=10)。
constexpr int kHttpTimeoutMs = 10 * 1000;
// 心跳间隔 15 秒 (joyinside_client.py:31 WS_PING_INTERVAL_SEC)。
constexpr int kPingIntervalMs = 15 * 1000;
// pong 超时 10 秒 (joyinside_client.py:32 WS_PINGPONG_TIMEOUT_SEC)。
constexpr int kPingTimeoutMs = 10 * 1000;
// 命令回包默认超时 5.0 秒 (audio_record_controller.py:855-904，基线 FB-033)。
constexpr int kCommandTimeoutMs = 5000;
// nonce 与 mid 都是 16 随机字节 → 32 个 hex 字符 (joyinside_client.py:41-50)。
constexpr int kRandomHexBytes = 16;
// uuid4 由 16 字节随机数拼成。
constexpr int kUuidBytes = 16;
// uuid4 里版本号与变体位的位置。
constexpr int kUuidVersionIndex = 6;
constexpr int kUuidVariantIndex = 8;
// 版本 4 的低 4 位模式与变体 10xx 的高 2 位模式。
constexpr int kUuidVersionBits = 0x40;
constexpr int kUuidVariantBits = 0x80;
// 取字节低 8 位的掩码。
constexpr int kByteMask = 0xFF;

// 取 n 字节随机数的十六进制文本。
QString randomHex(int byteCount)
{
    QByteArray bytes(byteCount, '\0');
    for (int index = 0; index < byteCount; ++index)
    {
        bytes[index] = static_cast<char>(QRandomGenerator::system()->bounded(kByteMask + 1));
    }
    return QString::fromLatin1(bytes.toHex());
}

// 生成 v4 UUID（8-4-4-4-12 小写 hex），对齐 Python 的 uuid.uuid4()。
QString randomUuid4()
{
    QByteArray bytes(kUuidBytes, '\0');
    for (int index = 0; index < kUuidBytes; ++index)
    {
        bytes[index] = static_cast<char>(QRandomGenerator::system()->bounded(kByteMask + 1));
    }
    bytes[kUuidVersionIndex] = static_cast<char>((bytes.at(kUuidVersionIndex) & 0x0F) | kUuidVersionBits);
    bytes[kUuidVariantIndex] = static_cast<char>((bytes.at(kUuidVariantIndex) & 0x3F) | kUuidVariantBits);
    const QString digits = QString::fromLatin1(bytes.toHex());
    return digits.left(8) + QLatin1Char('-') + digits.mid(8, 4) + QLatin1Char('-')
        + digits.mid(12, 4) + QLatin1Char('-') + digits.mid(16, 4) + QLatin1Char('-')
        + digits.right(12);
}

// 毫秒时间戳文本 (joyinside_client.py:36-38)。
QString timestampMsText()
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

// 功能：建客户端，把两个心跳定时器接好并记住源码常量。
// 参数说明：parent 是 Qt 父对象，负责释放。
// 返回：无。
JoyCloudClient::JoyCloudClient(QObject *parent)
    : QObject(parent)
    , m_pingIntervalMs(kPingIntervalMs)
    , m_pingTimeoutMs(kPingTimeoutMs)
{
    m_pingTimer.setSingleShot(false);
    m_pongTimer.setSingleShot(true);
    connect(&m_pingTimer, &QTimer::timeout, this, &JoyCloudClient::handlePingTick);
    connect(&m_pongTimer, &QTimer::timeout, this, &JoyCloudClient::handlePongTimeout);
}

// 功能：析构前停掉心跳并清掉命令超时定时器。
// 参数说明：无。
// 返回：无。
JoyCloudClient::~JoyCloudClient()
{
    stopHeartbeat();
    const QList<quint64> ids = m_pendingCommands.keys();
    for (quint64 requestId : ids)
    {
        finishCommand(requestId, false, QStringLiteral("WebSocket 已断开"));
    }
}

// 功能：换 HTTP 实现。
// 参数说明：http 是新的实现对象，可以为空。
// 返回：无。
void JoyCloudClient::setHttpTransport(HttpTransport *http)
{
    if (m_http != nullptr)
    {
        disconnect(m_http, nullptr, this, nullptr);
    }
    m_http = http;
    if (m_http == nullptr)
    {
        return;
    }
    connect(m_http, &HttpTransport::responded, this, &JoyCloudClient::handleHttpResponse);
    connect(m_http, &HttpTransport::failed, this, &JoyCloudClient::handleHttpFailure);
}

// 功能：换 WS 实现。
// 参数说明：ws 是新的实现对象，可以为空。
// 返回：无。
void JoyCloudClient::setWsTransport(WsTransport *ws)
{
    if (m_ws != nullptr)
    {
        disconnect(m_ws, nullptr, this, nullptr);
    }
    m_ws = ws;
    if (m_ws == nullptr)
    {
        return;
    }
    connect(m_ws, &WsTransport::opened, this, &JoyCloudClient::handleWsOpened);
    connect(m_ws, &WsTransport::textReceived, this, &JoyCloudClient::handleWsText);
    connect(m_ws, &WsTransport::closed, this, &JoyCloudClient::handleWsClosed);
    connect(m_ws, &WsTransport::pongReceived, &m_pongTimer, &QTimer::stop);
    connect(m_ws, &WsTransport::errorOccurred, this, [this](const QString &error)
    {
        // 建链阶段的异常对齐源码的 "WSS 异常"，连上之后对齐 on_error 的 "WebSocket error"。
        const QString text = m_connected ? QStringLiteral("WebSocket error: %1").arg(error)
                                         : QStringLiteral("WSS 异常: %1").arg(error);
        emit logLine(QStringLiteral("E"), text);
    });
    connect(m_ws, &WsTransport::binaryReceived, this, [this](const QByteArray &data)
    {
        emit rxFrame(QStringLiteral("BINARY"),
                     QStringLiteral("TTS mp3 %1 bytes").arg(data.size()),
                     QStringLiteral("<binary %1 bytes>").arg(data.size()));
        // 摘要只够看，播放要原字节，所以再发一条带数据的信号。
        emit binaryReceived(data);
    });
}

void JoyCloudClient::setCredentials(const JoyCredentials &credentials)
{
    m_credentials = credentials;
}

JoyCredentials JoyCloudClient::credentials() const
{
    return m_credentials;
}

// 功能：第一步取 token：先 getToken，拿到后再 register。
// 参数说明：无。
// 返回：无，结果走 tokenReady / tokenFailed。
void JoyCloudClient::fetchToken()
{
    if (m_http == nullptr)
    {
        return;
    }
    if (m_credentials.accessKeyId.isEmpty() || m_credentials.accessKeySecret.isEmpty())
    {
        failToken(QStringLiteral("accessKeyID/Secret 未填"));
        return;
    }
    HttpRequest request;
    request.url = QUrl(getTokenUrl());
    request.timeoutMs = kHttpTimeoutMs;
    request.headers.append(qMakePair(QStringLiteral("Content-Type"), QStringLiteral("application/json")));
    request.body = jsonCompactText(tokenRequestParams()).toUtf8();
    emit logLine(QStringLiteral("I"), QStringLiteral("POST getToken ..."));
    m_httpStep = HttpStep::Token;
    m_pendingHttpId = m_nextRequestId++;
    m_http->post(m_pendingHttpId, request);
}

// 功能：拼 getToken 请求体：四键签名 + vendorId (joyinside_client.py:98-109)。
// 参数说明：无。
// 返回：请求体对象。
QJsonObject JoyCloudClient::tokenRequestParams() const
{
    const QString timestampMs = timestampMsText();
    const QString nonce = randomHex(kRandomHexBytes);
    const QString signature = joyinsideSign(m_credentials.accessKeyId, m_credentials.accessKeySecret,
                                          timestampMs, nonce, QString());
    QJsonObject params;
    params[QStringLiteral("accessVersion")] = wsVersion();
    params[QStringLiteral("accessTimestamp")] = timestampMs;
    params[QStringLiteral("accessNonce")] = nonce;
    params[QStringLiteral("accessKeyId")] = m_credentials.accessKeyId;
    params[QStringLiteral("accessSign")] = signature;
    params[QStringLiteral("vendorId")] = m_credentials.vendorId;
    return params;
}

// 功能：拿到 accessToken 后发 device/register，取 botId。
// 参数说明：无。
// 返回：无，结果走 tokenReady / tokenFailed。
void JoyCloudClient::requestRegister()
{
    HttpRequest request;
    request.url = QUrl(deviceRegisterUrl());
    request.timeoutMs = kHttpTimeoutMs;
    request.headers.append(qMakePair(QStringLiteral("Authorization"),
                                     QStringLiteral("Bearer %1").arg(m_accessToken)));
    request.headers.append(qMakePair(QStringLiteral("Content-Type"),
                                     QStringLiteral("application/json; charset=utf-8")));
    request.body = jsonCompactText(registerRequestParams()).toUtf8();
    emit logLine(QStringLiteral("I"), QStringLiteral("POST device/register ..."));
    m_httpStep = HttpStep::Register;
    m_pendingHttpId = m_nextRequestId++;
    m_http->post(m_pendingHttpId, request);
}

// 功能：拼 register 请求体，deviceId 是 "<sn>#<md5(sn)>" (joyinside_client.py:129-136)。
// 参数说明：无。
// 返回：请求体对象。
QJsonObject JoyCloudClient::registerRequestParams() const
{
    const QString deviceId = m_credentials.sn + QLatin1Char('#')
        + md5Hex(m_credentials.sn.toUtf8());
    QJsonArray authedList;
    authedList.append(QStringLiteral("WANG_YI_CLOUD"));
    QJsonObject params;
    params[QStringLiteral("appId")] = m_credentials.appId;
    params[QStringLiteral("deviceId")] = deviceId;
    params[QStringLiteral("type")] = QStringLiteral("PHYSICAL_ROBOT");
    params[QStringLiteral("vendorId")] = m_credentials.vendorId;
    params[QStringLiteral("name")] = QStringLiteral("JD_AIoT");
    params[QStringLiteral("resourceAuthedList")] = authedList;
    return params;
}

// 功能：HTTP 响应分派，只认当前那一步的请求号。
// 参数说明：requestId 是请求号，response 是状态码与响应体。
// 返回：无。
void JoyCloudClient::handleHttpResponse(quint64 requestId, const HttpResponse &response)
{
    if (requestId != m_pendingHttpId)
    {
        return;
    }
    if (m_httpStep == HttpStep::Token)
    {
        handleTokenResponse(response);
        return;
    }
    if (m_httpStep == HttpStep::Register)
    {
        handleRegisterResponse(response);
    }
}

// 功能：HTTP 请求失败（网络错误、超时）。
// 参数说明：requestId 是请求号，error 是原因文本。
// 返回：无。
void JoyCloudClient::handleHttpFailure(quint64 requestId, const QString &error)
{
    if (requestId != m_pendingHttpId)
    {
        return;
    }
    const QString prefix = (m_httpStep == HttpStep::Token) ? QStringLiteral("getToken")
                                                           : QStringLiteral("register");
    m_httpStep = HttpStep::None;
    failToken(QStringLiteral("%1 请求失败: %2").arg(prefix).arg(error));
}

// 功能：解 getToken 回包：码值必须 0，且必须带 accessToken。
// 参数说明：response 是 HTTP 响应。
// 返回：无。
void JoyCloudClient::handleTokenResponse(const HttpResponse &response)
{
    emit logLine(QStringLiteral("I"),
                 QStringLiteral("getToken HTTP %1").arg(response.statusCode));
    const QJsonObject root = QJsonDocument::fromJson(response.body).object();
    if (!isZeroCode(root.value(QStringLiteral("code"))))
    {
        failToken(QStringLiteral("getToken code=%1 msg=%2")
                      .arg(jsonScalarText(root.value(QStringLiteral("code"))))
                      .arg(jsonScalarText(root.value(QStringLiteral("msg")))));
        return;
    }
    m_accessToken = root.value(QStringLiteral("accessToken")).toString();
    if (m_accessToken.isEmpty())
    {
        failToken(QStringLiteral("getToken 缺 accessToken"));
        return;
    }
    if (m_credentials.sn.isEmpty())
    {
        failToken(QStringLiteral("sn 未填, 无法 register"));
        return;
    }
    requestRegister();
}

// 功能：解 register 回包：state 必须 SUCCESS，data 必须是非空字符串。
// 参数说明：response 是 HTTP 响应。
// 返回：无。
void JoyCloudClient::handleRegisterResponse(const HttpResponse &response)
{
    emit logLine(QStringLiteral("I"),
                 QStringLiteral("register HTTP %1").arg(response.statusCode));
    const QJsonObject root = QJsonDocument::fromJson(response.body).object();
    if (root.value(QStringLiteral("state")).toString() != QLatin1String("SUCCESS"))
    {
        failToken(QStringLiteral("register state=%1")
                      .arg(jsonScalarText(root.value(QStringLiteral("state")))));
        return;
    }
    const QString botId = root.value(QStringLiteral("data")).toString();
    if (botId.isEmpty())
    {
        failToken(QStringLiteral("register 缺 botId"));
        return;
    }
    m_credentials.botId = botId;
    m_httpStep = HttpStep::None;
    emit tokenReady(m_accessToken, botId);
    emit logLine(QStringLiteral("I"), QStringLiteral("botId=%1").arg(botId));
}

// 功能：失败收尾：记一条 E 日志并发 tokenFailed。
// 参数说明：error 是给界面的文案。
// 返回：无。
void JoyCloudClient::failToken(const QString &error)
{
    emit logLine(QStringLiteral("E"), error);
    emit tokenFailed(error);
}

// 功能：第二步建链：拼带五键签名的地址后交给 WS 实现。
// 参数说明：无。
// 返回：无。
void JoyCloudClient::connectWss()
{
    if (m_ws == nullptr)
    {
        return;
    }
    QUrl url;
    if (!buildSignedUrl(&url))
    {
        emit logLine(QStringLiteral("E"),
                     QStringLiteral("建连失败: WS 凭据不全 (accessKey/botId)"));
        return;
    }
    emit logLine(QStringLiteral("I"), QStringLiteral("WSS connecting ..."));
    m_ws->openUrl(url);
}

// 功能：生成一次鉴权用的随机量：时间戳、nonce、五键签名、请求号与会话号。
// 参数说明：无。
// 返回：填好的鉴权参数。
JoyCloudClient::AuthParams JoyCloudClient::makeAuthParams() const
{
    AuthParams params;
    params.timestampMs = timestampMsText();
    params.nonce = randomHex(kRandomHexBytes);
    params.signature = joyinsideSign(m_credentials.accessKeyId, m_credentials.accessKeySecret,
                                     params.timestampMs, params.nonce, m_credentials.botId);
    params.requestId = randomUuid4();
    params.sessionId = params.requestId + QLatin1Char('-') + params.timestampMs;
    return params;
}

// 功能：拼 WSS 地址：固定 10 个查询参数，签名带 botId (joyinside_client.py:158-178)。
// 参数说明：url 是输出参数，成功时写入完整地址。
// 返回：true 表示拼好了；false 表示凭据不全。
bool JoyCloudClient::buildSignedUrl(QUrl *url)
{
    if (m_credentials.accessKeyId.isEmpty() || m_credentials.accessKeySecret.isEmpty()
        || m_credentials.botId.isEmpty())
    {
        return false;
    }
    const AuthParams auth = makeAuthParams();
    QUrl built(wssBaseUrl());
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("interruptCleanAsrBuf"), QStringLiteral("true"));
    query.addQueryItem(QStringLiteral("feature"), QStringLiteral("AUDIO_BOOK_V2"));
    query.addQueryItem(QStringLiteral("botId"), m_credentials.botId);
    query.addQueryItem(QStringLiteral("sessionId"), auth.sessionId);
    query.addQueryItem(QStringLiteral("requestId"), auth.requestId);
    query.addQueryItem(QStringLiteral("accessKeyId"), m_credentials.accessKeyId);
    query.addQueryItem(QStringLiteral("accessTimestamp"), auth.timestampMs);
    query.addQueryItem(QStringLiteral("accessNonce"), auth.nonce);
    query.addQueryItem(QStringLiteral("accessVersion"), wsVersion());
    query.addQueryItem(QStringLiteral("accessSign"), auth.signature);
    built.setQuery(query);
    *url = built;
    return true;
}

// 功能：链路连上：置状态、记日志、发会话开始帧、起心跳。
// 参数说明：无。
// 返回：无。
void JoyCloudClient::handleWsOpened()
{
    m_connected = true;
    emit connectionChanged(true);
    emit logLine(QStringLiteral("I"), QStringLiteral("WebSocket connected"));
    sessionBegin();
    startHeartbeat();
}

// 功能：收到文本帧：先看是不是命令回包，再按 contentType 摘要上报。
// 参数说明：text 是帧原文。
// 返回：无。
void JoyCloudClient::handleWsText(const QString &text)
{
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(text.toUtf8(), &parseError);
    if (!document.isObject())
    {
        emit logLine(QStringLiteral("W"),
                     QStringLiteral("JSON 解析失败: %1").arg(parseError.errorString()));
        return;
    }
    const QJsonObject root = document.object();
    dispatchCommandReply(root);
    const QString contentType = root.value(QStringLiteral("contentType")).toString();
    const QJsonObject content = root.value(QStringLiteral("content")).toObject();
    emit rxFrame(contentType, summarizeRx(contentType, content), jsonIndentedText(root));
}

// 功能：链路关闭：置状态、记日志、把所有等待命令唤醒失败。
// 参数说明：code 关闭码，reason 原因文本。
// 返回：无。
void JoyCloudClient::handleWsClosed(int code, const QString &reason)
{
    m_connected = false;
    stopHeartbeat();
    emit logLine(QStringLiteral("W"),
                 QStringLiteral("WebSocket closed code=%1 reason=%2").arg(code).arg(reason));
    failAllCommands(QStringLiteral("WebSocket 已断开"));
    emit connectionChanged(false);
}

// 功能：主动断开：清状态、停心跳、唤醒命令、关链路。
// 参数说明：无。
// 返回：无。
void JoyCloudClient::disconnectWss()
{
    m_connected = false;
    stopHeartbeat();
    failAllCommands(QStringLiteral("WebSocket 已断开"));
    if (m_ws != nullptr)
    {
        m_ws->closeSocket();
    }
}

bool JoyCloudClient::isConnected() const
{
    return m_connected;
}

QString JoyCloudClient::sessionMid() const
{
    return m_mid;
}

// 功能：发会话开始帧（EVENT/CLIENT_VOICE_CHAT_UPDATE），可选带 MCP 信息。
// 参数说明：无。
// 返回：true 表示已发出。
bool JoyCloudClient::sessionBegin()
{
    m_mid = randomHex(kRandomHexBytes);
    QJsonObject content;
    content[QStringLiteral("eventType")] = QStringLiteral("CLIENT_VOICE_CHAT_UPDATE");
    content[QStringLiteral("eventData")] = sessionEventData();
    QJsonObject object;
    object[QStringLiteral("mid")] = m_mid;
    object[QStringLiteral("contentType")] = QStringLiteral("EVENT");
    object[QStringLiteral("content")] = content;
    return sendJsonObject(object);
}

// 功能：拼会话开始帧的 eventData：音频参数 + 可选 MCP 服务信息 (joyinside_client.py:288-313)。
// 参数说明：无。
// 返回：eventData 对象。
QJsonObject JoyCloudClient::sessionEventData()
{
    QJsonObject output;
    output[QStringLiteral("codec")] = QStringLiteral("mp3");
    output[QStringLiteral("frameSizeMs")] = QStringLiteral("20");
    output[QStringLiteral("sampleRate")] = QStringLiteral("16000");
    output[QStringLiteral("enableOpusCbr")] = true;
    QJsonObject input;
    input[QStringLiteral("codec")] = QStringLiteral("opus");
    input[QStringLiteral("sampleRate")] = QStringLiteral("16000");
    QJsonObject audio;
    audio[QStringLiteral("binary")] = true;
    audio[QStringLiteral("output")] = output;
    audio[QStringLiteral("input")] = input;
    QJsonObject eventData;
    eventData[QStringLiteral("audio")] = audio;
    const QJsonObject features = mcpFeatureData();
    if (!features.isEmpty())
    {
        eventData[QStringLiteral("features")] = features;
    }
    return eventData;
}

// 功能：三样凭据齐全时生成 MCP 服务信息，JWT 是 deviceToken 签的 HS256。
// 参数说明：无。
// 返回：features 对象；凭据不全返回空对象。
QJsonObject JoyCloudClient::mcpFeatureData()
{
    if (m_credentials.sn.isEmpty() || m_credentials.botId.isEmpty()
        || m_credentials.deviceToken.isEmpty())
    {
        return QJsonObject();
    }
    const qint64 nowSec = QDateTime::currentSecsSinceEpoch();
    const QString jwt = jwtHs256(m_credentials.sn, m_credentials.deviceToken, nowSec);
    if (jwt.isEmpty())
    {
        emit logLine(QStringLiteral("W"),
                     QStringLiteral("JWT 生成失败, 走 audio-only: deviceToken 为空"));
        return QJsonObject();
    }
    QJsonObject mcp;
    mcp[QStringLiteral("serverInfo")] = buildMcpServerInfo(jwt);
    QJsonObject features;
    features[QStringLiteral("mcp")] = mcp;
    return features;
}

// 功能：拼 MCP 的 serverInfo 节点：label 固定 jd-iot，properties 带 did/botId/deviceToken。
// 参数说明：jwt 是 deviceToken 签出来的令牌。
// 返回：serverInfo 对象。
QJsonObject JoyCloudClient::buildMcpServerInfo(const QString &jwt) const
{
    QJsonObject properties;
    properties[QStringLiteral("did")] = m_credentials.sn;
    properties[QStringLiteral("botId")] = m_credentials.botId;
    properties[QStringLiteral("deviceToken")] = QStringLiteral("Bearer %1").arg(jwt);
    QJsonObject serverInfo;
    serverInfo[QStringLiteral("label")] = QStringLiteral("jd-iot");
    serverInfo[QStringLiteral("properties")] = properties;
    return serverInfo;
}

// 功能：发一条 JSON 上行帧，未连接时丢弃并记日志。
// 参数说明：object 是要发的帧。
// 返回：true 表示已交给 WS 实现。
bool JoyCloudClient::sendJsonObject(const QJsonObject &object)
{
    if (m_ws == nullptr || !m_connected)
    {
        emit logLine(QStringLiteral("W"), QStringLiteral("未连接, 丢弃发送"));
        return false;
    }
    if (!m_ws->sendText(jsonCompactText(object)))
    {
        emit logLine(QStringLiteral("E"), QStringLiteral("send 失败"));
        return false;
    }
    const QJsonObject content = object.value(QStringLiteral("content")).toObject();
    emit txFrame(object.value(QStringLiteral("contentType")).toString(),
                 content.value(QStringLiteral("eventType")).toString(),
                 jsonIndentedText(object));
    return true;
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
// 返回：true 表示两条都发出了。
bool JoyCloudClient::sendInterrupt()
{
    if (!requireSessionMid())
    {
        return false;
    }
    const bool finishSent = sendMidFrame(m_mid, QStringLiteral("EVENT"),
                                         eventOnlyContent(QStringLiteral("CLIENT_AUDIO_FINISH")));
    const bool interruptSent = sendMidFrame(m_mid, QStringLiteral("EVENT"),
                                            eventOnlyContent(QStringLiteral("CLIENT_INTERRUPT")));
    return finishSent && interruptSent;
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
    return sendMidFrame(randomHex(kRandomHexBytes), QStringLiteral("TEXT"), content);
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
    return sendMidFrame(randomHex(kRandomHexBytes), QStringLiteral("EVENT"),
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
                        timestampMsText());
}

// 功能：有声书停止 (joyinside_client.py:401-409)，带播放进度与是否播完。
// 参数说明：bookId 书号；chapterId 章节号；progress 进度；finish 是否已播完。
// 返回：true 表示已发出。
bool JoyCloudClient::bookStop(const QString &bookId, const QString &chapterId, int progress,
                              bool finish)
{
    if (!requireSessionMid())
    {
        return false;
    }
    QJsonObject eventData;
    eventData[QStringLiteral("bookId")] = bookId;
    eventData[QStringLiteral("chapterId")] = chapterId;
    eventData[QStringLiteral("progress")] = progress;
    eventData[QStringLiteral("finish")] = finish;
    return sendMidFrame(m_mid, QStringLiteral("AUDIO_BOOK"),
                        eventContent(QStringLiteral("AUDIO_BOOK_STOP"), eventData),
                        timestampMsText());
}

// 功能：有声书心跳 (joyinside_client.py:411-415)，eventData 是空对象。
// 参数说明：无。
// 返回：true 表示已发出。
bool JoyCloudClient::bookPing()
{
    if (!requireSessionMid())
    {
        return false;
    }
    return sendMidFrame(m_mid, QStringLiteral("AUDIO_BOOK"),
                        eventContent(QStringLiteral("AUDIO_BOOK_PING"), QJsonObject()),
                        timestampMsText());
}

// 功能：发一条要等回包的命令，并挂上 5 秒超时。
// 参数说明：name 命令名，params 参数对象。
// 返回：请求号；0 表示没发出去。
quint64 JoyCloudClient::sendCommand(const QString &name, const QJsonObject &params)
{
    if (!m_connected)
    {
        emit logLine(QStringLiteral("W"), QStringLiteral("WebSocket 未连接"));
        emit commandFinished(0, false, QStringLiteral("WebSocket 未连接"));
        return 0;
    }
    const quint64 requestId = m_nextRequestId++;
    const QString key = randomHex(kRandomHexBytes);
    QJsonObject object;
    object[QStringLiteral("request_id")] = key;
    object[QStringLiteral("command")] = name;
    object[QStringLiteral("params")] = params;
    if (!sendJsonObject(object))
    {
        return 0;
    }
    PendingCommand pending;
    pending.name = name;
    pending.timer = new QTimer(this);
    pending.timer->setSingleShot(true);
    connect(pending.timer, &QTimer::timeout, this, [this, requestId, name]()
    {
        finishCommand(requestId, false, QStringLiteral("%1 响应超时").arg(name));
    });
    pending.timer->start(kCommandTimeoutMs);
    m_pendingCommands.insert(requestId, pending);
    m_commandKeys.insert(key, requestId);
    return requestId;
}

// 功能：命中命令回包就唤醒等待者；字段不全时交给超时处理。
// 参数说明：root 是收到的 JSON。
// 返回：true 表示这条是命令回包。
bool JoyCloudClient::dispatchCommandReply(const QJsonObject &root)
{
    const QString key = root.value(QStringLiteral("request_id")).toString();
    if (key.isEmpty() || !m_commandKeys.contains(key))
    {
        return false;
    }
    const quint64 requestId = m_commandKeys.take(key);
    const QString name = m_pendingCommands.value(requestId).name;
    const QJsonValue okValue = root.value(QStringLiteral("ok"));
    if (!okValue.isBool())
    {
        return true;
    }
    if (okValue.toBool())
    {
        finishCommand(requestId, true, QString());
        return true;
    }
    const QString error = root.value(QStringLiteral("error")).toString();
    finishCommand(requestId, false,
                  error.isEmpty() ? QStringLiteral("%1 失败").arg(name) : error);
    return true;
}

// 功能：结束一条命令：停超时定时器、清表、发结果。
// 参数说明：requestId 请求号，ok 是否成功，error 失败原因。
// 返回：无。
void JoyCloudClient::finishCommand(quint64 requestId, bool ok, const QString &error)
{
    if (!m_pendingCommands.contains(requestId))
    {
        return;
    }
    const PendingCommand pending = m_pendingCommands.take(requestId);
    const QList<QString> keys = m_commandKeys.keys(requestId);
    for (const QString &key : keys)
    {
        m_commandKeys.remove(key);
    }
    if (pending.timer != nullptr)
    {
        pending.timer->stop();
        pending.timer->deleteLater();
    }
    emit commandFinished(requestId, ok, error);
}

// 功能：断线时把全部等待中的命令唤醒为失败。
// 参数说明：error 是失败原因。
// 返回：无。
void JoyCloudClient::failAllCommands(const QString &error)
{
    const QList<quint64> ids = m_pendingCommands.keys();
    for (quint64 requestId : ids)
    {
        finishCommand(requestId, false, error);
    }
}

// 功能：开始心跳：按源码的 15 秒发 ping。
// 参数说明：无。
// 返回：无。
void JoyCloudClient::startHeartbeat()
{
    m_pingTimer.start(m_pingIntervalMs);
    m_pongTimer.stop();
}

// 功能：停掉两个心跳定时器。
// 参数说明：无。
// 返回：无。
void JoyCloudClient::stopHeartbeat()
{
    m_pingTimer.stop();
    m_pongTimer.stop();
}

// 功能：一次心跳：发 ping，并开始等 pong；上一条 pong 还没回来时不再发下一条。
// 参数说明：无。
// 返回：无。
void JoyCloudClient::handlePingTick()
{
    if (m_ws == nullptr || m_pongTimer.isActive())
    {
        return;
    }
    m_ws->sendPing();
    m_pongTimer.start(m_pingTimeoutMs);
}

// 功能：pong 超时按断线处理：记错误并关链路（源码由 websocket-client 抛 ping timeout）。
// 参数说明：无。
// 返回：无。
void JoyCloudClient::handlePongTimeout()
{
    // 「ping timeout」这串来自 websocket-client 内部，未在 Python 源码里出现，文案属未确认。
    emit logLine(QStringLiteral("E"), QStringLiteral("WebSocket error: ping timeout"));
    if (m_ws != nullptr)
    {
        m_ws->closeSocket();
    }
}

int JoyCloudClient::pingIntervalMs() const
{
    return m_pingIntervalMs;
}

int JoyCloudClient::pingTimeoutMs() const
{
    return m_pingTimeoutMs;
}

void JoyCloudClient::setHeartbeatTiming(int intervalMs, int timeoutMs)
{
    m_pingIntervalMs = intervalMs;
    m_pingTimeoutMs = timeoutMs;
}

bool JoyCloudClient::heartbeatRunning() const
{
    return m_pingTimer.isActive();
}
}
