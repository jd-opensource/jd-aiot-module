#pragma once

#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QUrl>

#include "transport/http_transport.h"
#include "transport/ws_transport.h"

// 云端 JOYINSIDE 客户端：getToken → device/register → 建 WSS 三步，心跳 15 秒/10 秒，
// open/message/error/close 四类事件各发一条语义信号，文案逐字对齐 Python 源码。
// 线程约束：可以被 moveToThread，内部只有 QTimer、不开线程；HTTP 与 WS 都走注入接口，
// 单测不起真实网络。断线时把所有等待回包的命令唤醒为失败。
//
// fetchToken ──► getToken ──► register ──► tokenReady
// connectWss ──► WSS 建链 ──► opened ──► 自动发会话开始帧 ──► 心跳 15/10
//                                   └─ closed/error ──► 命令全部唤醒失败

namespace transport
{
// 云端凭据，键名与 credentials.json 的 joyinside 段一致。
struct JoyCredentials
{
    QString accessKeyId;      // accessKeyID
    QString accessKeySecret;  // accessKeySecret
    QString appId;            // appId
    QString vendorId;         // vendorId
    QString sn;               // 设备 SN/MAC
    QString botId;            // botId，空表示还没取到
    QString deviceToken;      // deviceToken，空表示会话帧不带 MCP 信息
};

class JoyCloudClient : public QObject
{
    Q_OBJECT

public:
    explicit JoyCloudClient(QObject *parent = nullptr);
    ~JoyCloudClient() override;

    // 注入 HTTP 实现；不接管所有权。重复设置会换掉旧的。
    void setHttpTransport(HttpTransport *http);
    // 注入 WS 实现；不接管所有权。
    void setWsTransport(WsTransport *ws);
    void setCredentials(const JoyCredentials &credentials);
    JoyCredentials credentials() const;

    // 第一步：先 getToken 再 device/register，两步都成功才发 tokenReady。
    void fetchToken();
    // 第二步：按当前凭据建 WSS。
    void connectWss();
    // 主动断开：停心跳、唤醒命令失败、关链路。
    void disconnectWss();
    bool isConnected() const;
    // 当前会话 mid；空表示还没发过会话开始帧。
    QString sessionMid() const;
    // 发会话开始帧（EVENT/CLIENT_VOICE_CHAT_UPDATE）。返回 false 表示没发出去。
    bool sessionBegin();
    // 发一条要等回包的命令。参数说明：name 命令名、params 参数对象。
    // 返回请求号；0 表示没发出去（未连接或发送失败）。
    quint64 sendCommand(const QString &name, const QJsonObject &params = QJsonObject());
    // 心跳间隔毫秒，默认就是源码的 15 秒。
    int pingIntervalMs() const;
    // 心跳超时毫秒，默认就是源码的 10 秒。
    int pingTimeoutMs() const;
    // 单测用：缩短心跳间隔与超时，默认值即源码常量。
    void setHeartbeatTiming(int intervalMs, int timeoutMs);
    bool heartbeatRunning() const;

signals:
    // 一条日志。参数说明：level 是 V/D/I/W/E 中的等级字母，text 是日志原文。
    void logLine(const QString &level, const QString &text);
    // 链路状态变化。参数说明：connected 为 true 表示已连上。
    void connectionChanged(bool connected);
    // 取到 token 与 botId。参数说明：accessToken 访问令牌，botId 机器人号。
    void tokenReady(const QString &accessToken, const QString &botId);
    // 取 token 或 register 失败。参数说明：error 是文案。
    void tokenFailed(const QString &error);
    // 发出一帧。参数说明：contentType 帧类型，summary 摘要，rawJson 原文。
    void txFrame(const QString &contentType, const QString &summary, const QString &rawJson);
    // 收到一帧。参数说明：contentType 帧类型，summary 摘要，rawJson 原文。
    void rxFrame(const QString &contentType, const QString &summary, const QString &rawJson);
    // 命令回包或失败。参数说明：requestId 请求号（0 表示没发出去），ok 是否成功，error 失败原因。
    void commandFinished(quint64 requestId, bool ok, const QString &error);

private:
    // 一条等待回包的命令。
    struct PendingCommand
    {
        QString name;      // 命令名，失败文案里要用
        QTimer *timer = nullptr;  // 这个请求自己的超时定时器
    };

    enum class HttpStep
    {
        None,
        Token,
        Register
    };

    // 一次鉴权用到的随机量：时间戳、nonce、签名、请求号与会话号。
    struct AuthParams
    {
        QString timestampMs;  // 毫秒时间戳文本
        QString nonce;        // 32 位 hex 随机串
        QString signature;    // 五键签名结果
        QString requestId;    // uuid4
        QString sessionId;    // requestId 加时间戳
    };

    // 生成一次鉴权用的随机量。
    AuthParams makeAuthParams() const;
    // MCP 服务信息里的 serverInfo 节点。
    QJsonObject buildMcpServerInfo(const QString &jwt) const;

    // getToken 请求体。
    QJsonObject tokenRequestParams() const;
    // device/register 请求体。
    QJsonObject registerRequestParams() const;
    // 发 register 请求，token 拿到后走这一步。
    void requestRegister();
    // HTTP 响应分派。
    void handleHttpResponse(quint64 requestId, const HttpResponse &response);
    void handleHttpFailure(quint64 requestId, const QString &error);
    void handleTokenResponse(const HttpResponse &response);
    void handleRegisterResponse(const HttpResponse &response);
    // 失败收尾：记日志并发 tokenFailed。
    void failToken(const QString &error);
    // 拼带签名的 WSS 地址；凭据不全返回 false。
    bool buildSignedUrl(QUrl *url);
    // WS 四类回调的处理。
    void handleWsOpened();
    void handleWsText(const QString &text);
    void handleWsClosed(int code, const QString &reason);
    // 会话开始帧的 eventData。
    QJsonObject sessionEventData();
    // MCP 服务信息；三样凭据不全时返回空对象。
    QJsonObject mcpFeatureData();
    // 发一条 JSON 上行帧，成功时发 txFrame。
    bool sendJsonObject(const QJsonObject &object);
    // 命中命令回包就唤醒等待者；返回 true 表示这条是命令回包。
    bool dispatchCommandReply(const QJsonObject &root);
    // 结束一条命令并清掉它的超时定时器。
    void finishCommand(quint64 requestId, bool ok, const QString &error);
    // 断线时把全部等待中的命令唤醒为失败。
    void failAllCommands(const QString &error);
    void startHeartbeat();
    void stopHeartbeat();
    void handlePingTick();
    void handlePongTimeout();

    HttpTransport *m_http = nullptr;              // 注入的 HTTP 实现，不接管所有权
    WsTransport *m_ws = nullptr;                  // 注入的 WS 实现，不接管所有权
    JoyCredentials m_credentials;                 // 当前凭据
    QString m_accessToken;                        // getToken 拿到的访问令牌
    QString m_mid;                                // 会话 mid
    bool m_connected = false;                     // 链路是否已连上
    HttpStep m_httpStep = HttpStep::None;         // 当前在跑哪一步 HTTP
    quint64 m_pendingHttpId = 0;                  // 正在等的 HTTP 请求号
    quint64 m_nextRequestId = 1;                  // 下一个可用的请求号
    QHash<quint64, PendingCommand> m_pendingCommands;  // 请求号 → 等待中的命令
    QHash<QString, quint64> m_commandKeys;        // request_id 文本 → 请求号
    QTimer m_pingTimer;                           // 心跳间隔定时器
    QTimer m_pongTimer;                           // pong 超时定时器
    int m_pingIntervalMs = 0;                     // 心跳间隔，构造时置源码常量
    int m_pingTimeoutMs = 0;                      // pong 超时，构造时置源码常量
};
}
