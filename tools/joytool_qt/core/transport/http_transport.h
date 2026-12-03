#pragma once

#include <QByteArray>
#include <QList>
#include <QObject>
#include <QPair>
#include <QString>
#include <QUrl>
#include <QtGlobal>

// 云端 HTTP 的窄接口：getToken 与 device/register 都走它，单测用假实现替换真实网络。
// 线程约束：调用与回调在同一个线程；实现不阻塞调用方，结果经信号回来。
//
// post(requestId, request) ──► responded / failed(requestId, ...) ──► 云端客户端

namespace transport
{
// 一次 POST 请求，字段与 Python 的 requests.post 参数一一对应。
struct HttpRequest
{
    QUrl url;                                  // 完整地址
    QByteArray body;                           // JSON 请求体
    QList<QPair<QString, QString>> headers;    // 请求头，键值都按原文发
    int timeoutMs = 0;                         // 超时毫秒数
};

// 一次响应。
struct HttpResponse
{
    int statusCode = 0;    // HTTP 状态码
    QByteArray body;       // 响应体原文
};

class HttpTransport : public QObject
{
    Q_OBJECT

public:
    explicit HttpTransport(QObject *parent = nullptr);
    ~HttpTransport() override;

    // 发一次 POST。参数说明：requestId 由调用方生成、原样回传；request 是请求内容。
    virtual void post(quint64 requestId, const HttpRequest &request) = 0;

signals:
    // 收到响应。参数说明：requestId 是发请求时的号码，response 是状态码与响应体。
    void responded(quint64 requestId, const transport::HttpResponse &response);
    // 请求失败（网络错误、超时）。参数说明：error 是给日志用的原因文本。
    void failed(quint64 requestId, const QString &error);

private:
    Q_DISABLE_COPY(HttpTransport)
};
}

Q_DECLARE_METATYPE(transport::HttpResponse)
