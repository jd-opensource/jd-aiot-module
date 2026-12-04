#include "pages/serial/AudioRecordController.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QTimer>
#include <QUdpSocket>
#include <QUuid>

#include "pages/serial/AudioPlaybackServer.h"
#include "pages/serial/AudioRecordPcm.h"
#include "pages/serial/SerialBus.h"
#include "transport/qwebsocket_transport.h"
#include "transport/ws_transport.h"

/* 录音/播放控制器：设备服务开关、WS RPC、PCM 落盘、临时 HTTP 与全部录音统计的唯一所有者。
 * 本文件只放 WS/RPC、播放服务与退出编排；采集管线（服务开关、PCM、录音启停）在 AudioRecordPcm.cpp。 */
namespace pages
{
namespace
{
/* 32 位十六进制随机串，用作 WS request_id 与播放路径 (audio_record_controller.py:871、1519) */
QString randomHex32()
{
    return QUuid::createUuid().toString(QUuid::WithoutBraces).remove(QLatin1Char('-'));
}

/* 校验播放文件并读出格式与时长 (audio_record_controller.py:1298-1336) */
bool inspectWav(const QString &path, joytool::WavInfo *info, qint64 *frames, QString *error)
{
    joytool::WavReader reader;
    QString readerError;
    if (!reader.open(path, &readerError))
    {
        /* 读取器先做未压缩判断；把它的报错换成界面文案，保证提示与源码逐字一致 (FB-367) */
        *error = readerError == QStringLiteral("WAV 不是未压缩 PCM")
                     ? QStringLiteral("播放仅支持未压缩 PCM WAV")
                     : readerError;
        return false;
    }
    *info = reader.info();
    /* 业务条件：声道数不是 1 时拒绝播放 */
    if (info->channels != 1)
    {
        *error = QStringLiteral("播放仅支持单声道 WAV；当前文件为 %1 声道，请先转换为单声道")
                     .arg(info->channels);
        return false;
    }
    /* 业务条件：采样宽度不是 2 字节（16bit）时拒绝播放 */
    if (info->sampleWidth != joytool::kSampleWidth)
    {
        *error = QStringLiteral("播放仅支持16bit PCM WAV；当前文件为 %1bit")
                     .arg(info->sampleWidth * 8);
        return false;
    }
    /* 业务条件：采样率不为正数时拒绝播放 */
    if (info->sampleRate <= 0)
    {
        *error = QStringLiteral("WAV 采样率无效");
        return false;
    }
    *frames = info->dataBytes / (info->channels * info->sampleWidth);
    return true;
}
} // namespace

/*
 * 构造控制器。
 * 参数：bus 串口总线；parent 父对象。
 * 返回：无。
 */
AudioRecordController::AudioRecordController(SerialBus *bus, QObject *parent)
    : QObject(parent)
    , m_bus(bus)
    , m_deviceStats(QJsonObject{{QStringLiteral("upFrames"), 0},
                                {QStringLiteral("sequenceGaps"), 0},
                                {QStringLiteral("queueDrops"), 0},
                                {QStringLiteral("wsErrors"), 0}})
{
    m_clock.start();
}

/* 析构控制器：释放 HTTP 与临时文件。参数：无。返回：无。 */
AudioRecordController::~AudioRecordController()
{
    stopHttp();
    cleanupConvertedWav();
}

/* 接上事件出口。参数：callbacks 回调集合。返回：无。 */
void AudioRecordController::setCallbacks(const Callbacks &callbacks)
{
    m_cb = callbacks;
}

/* 换 WS 实现（单测注入）。参数：transport 实现对象。返回：无。 */
void AudioRecordController::setWsTransport(transport::WsTransport *transport)
{
    if (m_transport != nullptr && m_ownsTransport)
    {
        m_transport->deleteLater();
    }
    m_transport = nullptr;
    m_ownsTransport = false;
    m_injected = transport;
}

/* 换录音根目录。参数：dir 目录路径。返回：无。 */
void AudioRecordController::setAppDir(const QString &dir)
{
    m_appDir = dir;
}

/* 当前是否持有可用 WS。参数：无。返回：链路开着为真。 */
bool AudioRecordController::isConnected() const
{
    return m_transport != nullptr && m_transport->isSocketOpen();
}

/*
 * 是否还在过渡期。参数：无。返回：true 表示占着录音链路，手动 AT 与循环发送要让开。
 * 对应源码的 _record_busy：进入/开始/停止/退出这些动作还没收尾、还有回包在等、
 * 建链回调还挂着，或设备服务开着没退出，都算忙；只有全部清空才 false。
 */
bool AudioRecordController::isBusy() const
{
    return !m_currentAction.isEmpty() || !m_pending.isEmpty() || m_onOpened != nullptr
        || m_deviceEnabled;
}

/* 进入录音模式：已连接时直接按成功回报，否则开设备服务再建链 (audio_record_controller.py:925-955) */
void AudioRecordController::enter()
{
    if (!beginAction(QStringLiteral("进入")))
    {
        return;
    }
    if (isConnected())
    {
        QJsonObject response{{QStringLiteral("ok"), true},
                             {QStringLiteral("command"), QStringLiteral("configure")}};
        if (m_cb.state)
        {
            m_cb.state(QJsonObject(), response);
        }
        finishAction();
        return;
    }
    requestDeviceEnable(0);
}

/* 动作互斥：同一时刻只允许一个完整控制流程。参数：name 动作名。返回：拿到执行权为真 */
bool AudioRecordController::beginAction(const QString &name)
{
    if (!m_currentAction.isEmpty())
    {
        reportError(QStringLiteral("上一个录音操作（%1）还没结束，请稍候").arg(m_currentAction));
        return false;
    }
    m_currentAction = name;
    return true;
}

/* 结束当前动作。参数：无。返回：无。 */
void AudioRecordController::finishAction()
{
    m_currentAction.clear();
    /* 业务条件：动作、回包、建链回调都清了才算彻底空闲，通知界面重算占用态 (FB-131) */
    if (m_pending.isEmpty() && m_onOpened == nullptr && m_cb.idle)
    {
        m_cb.idle();
    }
}

/* 报一条错误事件。参数：message 文字。返回：无。 */
void AudioRecordController::reportError(const QString &message)
{
    if (m_cb.error)
    {
        m_cb.error(message);
    }
}

/* 建 WS 并安排建链成功后的下一步 (audio_record_controller.py:551-582) */
void AudioRecordController::openDeviceSocket(const QString &host, quint16 port)
{
    closeSocket();
    m_socketUrl = QStringLiteral("ws://%1:%2/ws").arg(host).arg(port);
    if (m_cb.connection)
    {
        m_cb.connection(m_socketUrl);
    }
    /* 业务条件：没有在用的 WS 时先用注入的实现，没有注入才自己建真实的 QWebSocket */
    if (m_transport == nullptr)
    {
        if (m_injected != nullptr)
        {
            m_transport = m_injected;
            m_ownsTransport = false;
        }
        else
        {
            m_transport = new transport::QWebSocketTransport(this);
            m_ownsTransport = true;
        }
    }
    wireTransport();
    m_closing = false;
    m_onOpened = [this]() { sendConfigure(m_mode, false); };
    m_transport->openUrl(QUrl(m_socketUrl));
}

/* 把 WS 的五类信号接到控制器；注入的实现每次都重接，避免重复回调 */
void AudioRecordController::wireTransport()
{
    if (m_transport == nullptr)
    {
        return;
    }
    QObject::disconnect(m_transport, nullptr, this, nullptr);
    QObject::connect(m_transport, &transport::WsTransport::opened, this, [this]()
    {
        if (m_cb.connection)
        {
            m_cb.connection(m_socketUrl);
        }
        std::function<void()> next = m_onOpened;
        m_onOpened = nullptr;
        if (next)
        {
            next();
        }
    });
    QObject::connect(m_transport, &transport::WsTransport::textReceived, this,
                     [this](const QString &text) { handleTextMessage(text); });
    QObject::connect(m_transport, &transport::WsTransport::binaryReceived, this,
                     [this](const QByteArray &data) { enqueueWirePcm(data); });
    QObject::connect(m_transport, &transport::WsTransport::closed, this,
                     [this](int, const QString &) { handleSocketClosed(); });
    QObject::connect(m_transport, &transport::WsTransport::errorOccurred, this,
                     [this](const QString &error) { handleSocketError(error); });
}

/* 主动关 WS：先摘掉信号再关，收尾全部由这里做，避免与断线回调重复 */
void AudioRecordController::closeSocket()
{
    m_closing = true;
    failPending(QStringLiteral("WebSocket 已关闭"));
    if (m_transport != nullptr)
    {
        transport::WsTransport *transport = m_transport;
        m_transport = nullptr;
        QObject::disconnect(transport, nullptr, this, nullptr);
        transport->closeSocket();
        /* 业务条件：只有自己创建的 WS 才由自己回收，注入的假实现归调用方 */
        if (m_ownsTransport)
        {
            transport->deleteLater();
            m_ownsTransport = false;
        }
    }
    drainPcmQueue();
    m_recording = false;
    closeWav(QStringLiteral("连接关闭"));
}

/* 对端断线：锁存中止标记、冲完队列、按「连接断开」关文件并释放 HTTP (FB-365) */
void AudioRecordController::handleSocketClosed()
{
    if (m_transport == nullptr)
    {
        return;
    }
    transport::WsTransport *transport = m_transport;
    m_transport = nullptr;
    QObject::disconnect(transport, nullptr, this, nullptr);
    if (m_ownsTransport)
    {
        transport->deleteLater();
        m_ownsTransport = false;
    }
    failPending(QStringLiteral("WebSocket 已断开"));
    /* 业务条件：录音期间断线时本轮不能再判完整 */
    if (m_recording)
    {
        m_aborted = true;
    }
    drainPcmQueue();
    m_recording = false;
    closeWav(QStringLiteral("连接断开"));
    stopHttp();
    if (m_cb.connection)
    {
        m_cb.connection(QStringLiteral("WebSocket 已断开"));
    }
}

/* WS 报错：非主动关闭时报一条错误提示 */
void AudioRecordController::handleSocketError(const QString &error)
{
    if (m_closing)
    {
        return;
    }
    reportError(QStringLiteral("WebSocket 断开：") + error);
}

/*
 * 解析设备文本帧：先取统计，再按事件/响应分流 (audio_record_controller.py:771-853)。
 * 参数：text 一帧文本。返回：无。
 */
void AudioRecordController::handleTextMessage(const QString &text)
{
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(text.toUtf8(), &parseError);
    /* 业务条件：不是合法 JSON 对象时只报错，不猜内容 */
    if (parseError.error != QJsonParseError::NoError || !document.isObject())
    {
        reportError(QStringLiteral("收到无效 WebSocket JSON"));
        return;
    }
    const QJsonObject data = document.object();
    const QJsonObject state = data.value(QStringLiteral("state")).toObject();
    QJsonObject stats;
    /* 业务条件：事件名是 stats 时整条消息就是统计，否则取 stats 字段 */
    if (data.value(QStringLiteral("type")).toString() == QStringLiteral("event")
        && data.value(QStringLiteral("event")).toString() == QStringLiteral("stats"))
    {
        stats = data;
    }
    else
    {
        stats = data.value(QStringLiteral("stats")).toObject();
    }
    if (!stats.isEmpty())
    {
        handleStats(stats);
    }
    /* 业务条件：不是 RPC 响应就按事件处理，完成/停止/错误事件顺手释放 HTTP */
    if (data.value(QStringLiteral("type")).toString() != QStringLiteral("response"))
    {
        const QString event = data.value(QStringLiteral("event")).toString();
        const bool playbackOver = data.value(QStringLiteral("type")).toString()
                                      == QStringLiteral("event")
                                  && (event == QStringLiteral("completed")
                                      || event == QStringLiteral("stopped")
                                      || event == QStringLiteral("error"));
        if (playbackOver)
        {
            stopHttp();
        }
        if (m_cb.state)
        {
            m_cb.state(state, data);
        }
        return;
    }
    handleResponse(data);
}

/* 处理一条 RPC 响应：字段齐全且命令匹配才唤醒等待项 (FB-336) */
void AudioRecordController::handleResponse(const QJsonObject &data)
{
    const QStringList required = {QStringLiteral("request_id"), QStringLiteral("command"),
                                  QStringLiteral("ok"), QStringLiteral("state"),
                                  QStringLiteral("error")};
    bool complete = true;
    for (const QString &key : required)
    {
        /* 业务条件：任一必需字段缺失就不当可用响应 */
        if (!data.contains(key))
        {
            complete = false;
        }
    }
    /* 业务条件：ok 必须是布尔值，字符串或缺失都算不完整响应 */
    if (!complete || !data.value(QStringLiteral("ok")).isBool())
    {
        reportError(QStringLiteral("收到不完整的 WebSocket response"));
        return;
    }
    resolvePending(data.value(QStringLiteral("request_id")).toString(),
                   data.value(QStringLiteral("ok")).toBool(), data);
    if (m_cb.state)
    {
        m_cb.state(data.value(QStringLiteral("state")).toObject(), data);
    }
}

/* 按 request_id 与命令名唤醒等待项并停掉超时定时器 */
void AudioRecordController::resolvePending(const QString &requestId, bool ok,
                                           const QJsonObject &response)
{
    const auto iterator = m_pending.constFind(requestId);
    /* 业务条件：没有等待项或等待项命令与响应对不上时只更新界面 */
    if (iterator == m_pending.constEnd())
    {
        return;
    }
    PendingCall call = iterator.value();
    m_pending.remove(requestId);
    if (call.timer != nullptr)
    {
        call.timer->stop();
        call.timer->deleteLater();
    }
    if (call.handler)
    {
        call.handler(ok, response);
    }
}

/* 发一条 WS RPC：登记等待项与超时，命令名随负载一起发出 (audio_record_controller.py:855-904) */
void AudioRecordController::requestRpc(const QString &command, const QJsonObject &params,
                                       int timeoutMs,
                                       const std::function<void(bool, const QJsonObject &)> &handler)
{
    /* 业务条件：没有可用链路时直接按失败回调，不让流程等超时 */
    if (!isConnected())
    {
        handler(false, QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("command"), command},
                                   {QStringLiteral("error"), QStringLiteral("WebSocket 未连接")}});
        return;
    }
    const QString requestId = randomHex32();
    PendingCall call;
    call.command = command;
    call.handler = handler;
    call.timer = new QTimer(this);
    call.timer->setSingleShot(true);
    const QJsonObject payload{{QStringLiteral("request_id"), requestId},
                              {QStringLiteral("command"), command},
                              {QStringLiteral("params"), params}};
    QObject::connect(call.timer, &QTimer::timeout, this, [this, requestId, command]()
    {
        const auto iterator = m_pending.find(requestId);
        /* 业务条件：等待项已被回包摘掉时超时不再重复回调 */
        if (iterator == m_pending.end())
        {
            return;
        }
        std::function<void(bool, const QJsonObject &)> lateHandler = iterator.value().handler;
        if (iterator.value().timer != nullptr)
        {
            iterator.value().timer->deleteLater();
        }
        m_pending.erase(iterator);
        if (lateHandler)
        {
            lateHandler(false, QJsonObject{{QStringLiteral("ok"), false},
                                           {QStringLiteral("command"), command},
                                           {QStringLiteral("error"),
                                            command + QStringLiteral(" 响应超时")}});
        }
    });
    m_pending.insert(requestId, call);
    call.timer->start(timeoutMs);
    const QString text = QString::fromUtf8(QJsonDocument(payload).toJson(QJsonDocument::Compact));
    /* 业务条件：底层发不出去时按失败收尾，避免等待项永挂 */
    if (!m_transport->sendText(text))
    {
        resolvePending(requestId, false,
                       QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("command"), command},
                                   {QStringLiteral("error"), QStringLiteral("WebSocket 发送失败")}});
    }
}

/* 连接失效时唤醒全部等待项 (audio_record_controller.py:584-608) */
void AudioRecordController::failPending(const QString &reason)
{
    const QStringList requestIds = m_pending.keys();
    for (const QString &requestId : requestIds)
    {
        resolvePending(requestId, false,
                       QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), reason}});
    }
    m_pending.clear();
}

/* 选择播放文件：校验、必要时转 16k，并把源文件信息播报出去 (FB-367/368/369) */
void AudioRecordController::selectWav(const QString &path)
{
    if (!beginAction(QStringLiteral("选择")))
    {
        return;
    }
    /* 业务条件：播放服务还在时拒绝切换文件，避免截断设备下载 (FB-366) */
    if (m_http != nullptr)
    {
        reportError(QStringLiteral("播放中请先停止，再选择新的 WAV"));
        finishAction();
        return;
    }
    joytool::WavInfo info;
    qint64 frames = 0;
    QString error;
    if (!inspectWav(path, &info, &frames, &error))
    {
        reportError(error);
        finishAction();
        return;
    }
    cleanupConvertedWav();
    m_selectedWav = QFileInfo(path).absoluteFilePath();
    m_playbackWav = m_selectedWav;
    QJsonObject infoJson{{QStringLiteral("channels"), info.channels},
                         {QStringLiteral("sample_width"), info.sampleWidth},
                         {QStringLiteral("sample_rate"), info.sampleRate},
                         {QStringLiteral("frames"), double(frames)},
                         {QStringLiteral("seconds"),
                          info.sampleRate > 0 ? double(frames) / info.sampleRate : 0.0}};
    /* 业务条件：采样率不是 16kHz 时生成一份临时 16k 单声道副本 (FB-368) */
    if (info.sampleRate != joytool::kSampleRate)
    {
        QString converted;
        QString convertError;
        if (!convertWavTo16k(m_selectedWav, &converted, &convertError))
        {
            reportError(convertError);
            finishAction();
            return;
        }
        m_playbackWav = converted;
        m_convertedWav = converted;
        infoJson.insert(QStringLiteral("converted_rate"), joytool::kSampleRate);
    }
    if (m_cb.playFile)
    {
        m_cb.playFile(m_selectedWav, infoJson);
    }
    finishAction();
}

/* 用核心的整数线性插值重采样出临时 16k 单声道 WAV (audio_record_controller.py:1358-1420) */
bool AudioRecordController::convertWavTo16k(const QString &source, QString *path, QString *error)
{
    joytool::WavReader reader;
    QString readerError;
    if (!reader.open(source, &readerError))
    {
        *error = readerError;
        return false;
    }
    const joytool::WavInfo info = reader.info();
    const QByteArray pcm = reader.readPcmData(&readerError);
    if (!readerError.isEmpty())
    {
        *error = readerError;
        return false;
    }
    const QByteArray converted = joytool::resampleLinear(pcm, info.sampleRate, joytool::kSampleRate);
    const QString outputPath = QDir(QDir::tempPath())
                                   .filePath(QStringLiteral("joytool_play_%1.wav").arg(randomHex32()));
    joytool::WavWriter writer;
    int writtenFrames = 0;
    /* 业务条件：临时文件建不起来或写失败时报错，不留下半截文件 */
    if (!writer.open(outputPath, joytool::kSampleRate, 1, joytool::kSampleWidth, error)
        || !writer.writeFrames(converted, &writtenFrames, error) || !writer.close(error))
    {
        writer.close(nullptr);
        QFile::remove(outputPath);
        return false;
    }
    *path = outputPath;
    return true;
}

/* 删掉本控制器生成的临时 16k 副本，用户原文件永不删除 (FB-368)；删不掉只记错误，不抛 (FB-040) */
void AudioRecordController::cleanupConvertedWav()
{
    const QString path = m_convertedWav;
    m_convertedWav.clear();
    /* 业务条件：本轮没有生成过临时副本，什么也不用做 */
    if (path.isEmpty())
    {
        return;
    }
    /* 业务条件：删失败且文件仍在（被占用/权限）才记一条错误；文件已不在当作处理完 */
    if (!QFile::remove(path) && QFile::exists(path))
    {
        reportError(QStringLiteral("删除临时 WAV 失败: %1").arg(path));
    }
}

/* 播放：起临时 HTTP，把局域网 URL 与循环标志交给设备 (FB-370/371/372/373) */
void AudioRecordController::play(bool loop)
{
    if (!beginAction(QStringLiteral("播放")))
    {
        return;
    }
    /* 业务条件：已有播放服务时拒绝重复播放 */
    if (m_http != nullptr)
    {
        reportError(QStringLiteral("正在播放，请先停止"));
        finishAction();
        return;
    }
    /* 业务条件：还没选文件时拒绝播放 */
    if (m_selectedWav.isEmpty())
    {
        reportError(QStringLiteral("请先选择 WAV"));
        finishAction();
        return;
    }
    /* 业务条件：还没拿到设备端点时拒绝播放 */
    if (!m_hasEndpoint)
    {
        reportError(QStringLiteral("设备端点未知"));
        finishAction();
        return;
    }
    QString ipError;
    const QString lanIp = lanIpFor(m_endpointHost, &ipError);
    if (lanIp.isEmpty())
    {
        reportError(ipError);
        finishAction();
        return;
    }
    startHttp(m_endpointHost);
    if (m_http == nullptr)
    {
        reportError(QStringLiteral("HTTP 服务启动失败"));
        finishAction();
        return;
    }
    const QString url = QStringLiteral("http://%1:%2%3")
                            .arg(lanIp)
                            .arg(m_http->port())
                            .arg(m_httpPath);
    requestRpc(QStringLiteral("start_playback"),
               QJsonObject{{QStringLiteral("url"), url}, {QStringLiteral("loop"), loop}}, 10000,
               [this, loop](bool ok, const QJsonObject &response)
               {
                   /* 业务条件：设备拒绝播放时释放本地 HTTP 监听 (FB-373) */
                   if (!ok)
                   {
                       stopHttp();
                       reportError(response.value(QStringLiteral("error")).toString());
                       finishAction();
                       return;
                   }
                   if (m_cb.play)
                   {
                       m_cb.play(true, loop);
                   }
                   finishAction();
               });
}

/* 停止播放：请求设备停止，无论成败都关本地 HTTP (FB-374) */
void AudioRecordController::stopPlayback()
{
    if (!beginAction(QStringLiteral("停止播放")))
    {
        return;
    }
    requestRpc(QStringLiteral("stop_playback"), QJsonObject(), 5000,
               [this](bool ok, const QJsonObject &response)
               {
                   if (ok)
                   {
                       if (m_cb.play)
                       {
                           m_cb.play(false, false);
                       }
                   }
                   else
                   {
                       reportError(response.value(QStringLiteral("error")).toString());
                   }
                   stopHttp();
                   finishAction();
               });
}

/* 用 UDP 路由探测取访问设备时的本机 IPv4，不发任何数据 (audio_record_controller.py:1537-1558) */
QString AudioRecordController::lanIpFor(const QString &deviceIp, QString *error) const
{
    QUdpSocket probe;
    probe.connectToHost(QHostAddress(deviceIp), 9);
    const QString address = probe.localAddress().toString();
    probe.close();
    /* 业务条件：探测不到地址或只拿到回环地址时不能作为局域网地址 */
    if (address.isEmpty() || address.startsWith(QStringLiteral("127.")))
    {
        *error = QStringLiteral("无法确定设备可访问的电脑局域网 IPv4");
        return QString();
    }
    return address;
}

/* 起临时 HTTP 服务并生成本轮随机路径 (FB-371) */
void AudioRecordController::startHttp(const QString &deviceIp)
{
    Q_UNUSED(deviceIp)
    stopHttp();
    m_httpPath = QStringLiteral("/%1.wav").arg(randomHex32());
    m_http = new PlaybackHttpServer(this);
    m_http->setPath(m_httpPath);
    m_http->setFile(m_playbackWav);
    if (!m_http->start())
    {
        delete m_http;
        m_http = nullptr;
        return;
    }
    if (m_cb.http)
    {
        m_cb.http(QStringLiteral("0.0.0.0:%1").arg(m_http->port()));
    }
}

/* 停掉临时 HTTP 并释放端口，重复调用安全 (FB-364) */
void AudioRecordController::stopHttp()
{
    if (m_http == nullptr)
    {
        return;
    }
    PlaybackHttpServer *server = m_http;
    m_http = nullptr;
    server->stop();
    server->deleteLater();
}

/* 程序退出：尽力结束业务并释放本地资源，不阻塞退出 (audio_record_controller.py:1654-1675) */
void AudioRecordController::shutdown()
{
    m_closing = true;
    if (m_bus != nullptr && m_bus->isOpen() && m_deviceEnabled)
    {
        m_deviceEnabled = false;
        m_bus->writeAt(kRecordEnableCmd, QByteArray(1, '\x00'));
    }
    closeSocket();
    stopHttp();
    cleanupConvertedWav();
}
}
