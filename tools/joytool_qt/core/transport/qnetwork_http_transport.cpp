#include "transport/qnetwork_http_transport.h"

#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>

namespace transport
{
// 功能：建网络管理器，供后续 POST 使用。
// 参数说明：parent 是 Qt 父对象，负责释放。
// 返回：无。
QNetworkHttpTransport::QNetworkHttpTransport(QObject *parent)
    : HttpTransport(parent)
    , m_manager(new QNetworkAccessManager(this))
{
}

QNetworkHttpTransport::~QNetworkHttpTransport() = default;

// 功能：发一次异步 POST，响应到达后回报状态码与响应体。
// 参数说明：requestId 是请求号，request 是地址、请求头、请求体与超时。
// 返回：无，结果经 responded / failed 回来。
void QNetworkHttpTransport::post(quint64 requestId, const HttpRequest &request)
{
    QNetworkRequest networkRequest(request.url);
    for (const QPair<QString, QString> &header : request.headers)
    {
        networkRequest.setRawHeader(header.first.toUtf8(), header.second.toUtf8());
    }
    networkRequest.setTransferTimeout(request.timeoutMs);
    QNetworkReply *reply = m_manager->post(networkRequest, request.body);
    connect(reply, &QNetworkReply::finished, this, [this, reply, requestId]()
    {
        if (reply->error() != QNetworkReply::NoError)
        {
            emit failed(requestId, reply->errorString());
            reply->deleteLater();
            return;
        }
        HttpResponse response;
        response.statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        response.body = reply->readAll();
        emit responded(requestId, response);
        reply->deleteLater();
    });
}
}
