#include "pages/serial/AudioRecordPcm.h"

#include <QDateTime>
#include <QDir>
#include <QJsonObject>
#include <QTimer>

#include "pages/serial/AudioPlaybackServer.h"
#include "pages/serial/AudioRecordController.h"
#include "pages/serial/SerialBus.h"

/* 录音采集管线：设备服务开关、PCM 入队与落盘、录音启停与退出收尾、指标与完整性。 */
namespace pages
{
namespace
{
/* 把设备线路 IP+端口解析成可建链的端点 (audio_record_controller.py:455-492) */
bool parseEndpoint(const QByteArray &payload, QString *host, quint16 *port, QString *error)
{
    if (payload.size() != 8)
    {
        *error = QStringLiteral("8FEE 长度错误：%1，应为8").arg(payload.size());
        return false;
    }
    const int result = quint8(payload.at(0));
    const int enabled = quint8(payload.at(1));
    const QString ip = QStringLiteral("%1.%2.%3.%4")
                           .arg(quint8(payload.at(2)))
                           .arg(quint8(payload.at(3)))
                           .arg(quint8(payload.at(4)))
                           .arg(quint8(payload.at(5)));
    const quint16 portValue = quint16((quint8(payload.at(6)) << 8) | quint8(payload.at(7)));
    /* 业务条件：结果码非零、服务未启用、IP 未分配或端口为零都拒绝端点 */
    if (result != 0 || enabled != 1 || ip == QStringLiteral("0.0.0.0") || portValue == 0)
    {
        *error = QStringLiteral("录音服务未开启：result=%1, enabled=%2, %3:%4")
                     .arg(result)
                     .arg(enabled)
                     .arg(ip)
                     .arg(portValue);
        return false;
    }
    *host = ip;
    *port = portValue;
    return true;
}

/* configure 参数字典，网站与工具共用 (FB-345) */
QJsonObject configureParams(int mode)
{
    return QJsonObject{{QStringLiteral("sample_rate"), joytool::kSampleRate},
                       {QStringLiteral("bits_per_sample"), joytool::kSampleWidth * 8},
                       {QStringLiteral("channels"), joytool::kWireChannels},
                       {QStringLiteral("mic_gain"), 34},
                       {QStringLiteral("channel_type"), QStringLiteral("MRNN")},
                       {QStringLiteral("joytool_mode"), mode}};
}

} // namespace

/* 发一帧 AT 并等回包；串口没开或写失败时按失败回调一次 (FB-340) */
void AudioRecordController::sendAt(quint16 aid, const QByteArray &payload, int timeoutMs,
                                   const std::function<void(bool, const QByteArray &)> &handler)
{
    if (m_bus == nullptr || !m_bus->isOpen())
    {
        handler(false, QByteArray());
        return;
    }
    const quint64 requestId = m_bus->sendAtRequest(
        aid, payload, timeoutMs, this,
        [handler](bool ok, const protocol::AtFrame &frame)
        { handler(ok, ok ? frame.payload : QByteArray()); });
    /* 业务条件：请求号 0 表示帧没写出去，立即按失败收尾，不让流程悬着 */
    if (requestId == 0)
    {
        m_bus->log(joytool::LogLevel::Monitor, QStringLiteral("!! 发送失败: 串口写入失败"));
        handler(false, QByteArray());
    }
}

/* 用 0x0FEE=1 打开设备录音服务，首次超时等 1.5 秒重试一次 (audio_record_controller.py:403-453) */
void AudioRecordController::requestDeviceEnable(int attempt)
{
    const qint64 remainMs = m_rebootGuardUntilMs - m_clock.elapsed();
    /* 业务条件：设备刚被 0x0FEE=0 重启过，保护期内先等，避免开启请求丢包 */
    if (remainMs > 0)
    {
        if (m_cb.wifi)
        {
            m_cb.wifi(QStringLiteral("设备正在重启，请稍候…"), QStringLiteral("--"));
        }
        QTimer::singleShot(int(remainMs), this, [this, attempt]()
        {
            m_rebootGuardUntilMs = 0;
            requestDeviceEnable(attempt);
        });
        return;
    }
    if (m_cb.wifi)
    {
        m_cb.wifi(QStringLiteral("正在连接 test1…"), QStringLiteral("--"));
    }
    sendAt(kRecordEnableCmd, QByteArray(1, '\x01'), kRecordEnableTimeoutMs,
           [this, attempt](bool ok, const QByteArray &payload)
           { handleEnableReply(ok, payload, attempt); });
}

/* 处理 0x8FEE 回包：解析端点后建 WS，超时按重试规则处理 */
void AudioRecordController::handleEnableReply(bool ok, const QByteArray &payload, int attempt)
{
    QString host;
    quint16 port = 0;
    QString error;
    /* 业务条件：回包成功且端点可用才算服务开启 */
    if (ok && parseEndpoint(payload, &host, &port, &error))
    {
        m_deviceEnabled = true;
        m_endpointHost = host;
        m_endpointPort = port;
        m_hasEndpoint = true;
        if (m_cb.wifi)
        {
            m_cb.wifi(QStringLiteral("test1 已连接 %1").arg(host), host);
        }
        openDeviceSocket(host, port);
        return;
    }
    /* 业务条件：第一次失败可能是设备重启窗口丢包，等一下重试；第二次才报错 */
    if (attempt == 0)
    {
        QTimer::singleShot(kRecordEnableRetryGapMs, this, [this]() { requestDeviceEnable(1); });
        return;
    }
    abandonEnter(ok ? error
                    : QStringLiteral("设备未响应录音服务开启请求：可能仍在重启，请等 3 秒后重试"));
}

/* 进入失败统一收尾：尽力关服务、清端点、报连接失败与原因 */
void AudioRecordController::abandonEnter(const QString &message)
{
    disableDeviceService(1000, [](bool, const QString &) {});
    closeSocket();
    m_hasEndpoint = false;
    if (m_cb.connection)
    {
        m_cb.connection(QStringLiteral("连接失败"));
    }
    reportError(message);
    finishAction();
}

/* 收设备统计：更新序号、丢帧与设备错误数，录音中顺带刷指标 (FB-363) */
void AudioRecordController::handleStats(const QJsonObject &stats)
{
    const QStringList keys = {QStringLiteral("upFrames"), QStringLiteral("sequenceGaps"),
                              QStringLiteral("queueDrops"), QStringLiteral("wsErrors")};
    for (const QString &key : keys)
    {
        /* 业务条件：设备只上报部分字段时，其余字段保留上次值 */
        if (stats.contains(key))
        {
            m_deviceStats[key] = stats.value(key);
        }
    }
    m_stats.sequenceGaps = m_deviceStats.value(QStringLiteral("sequenceGaps")).toInt();
    m_stats.deviceQueueDrops = m_deviceStats.value(QStringLiteral("queueDrops")).toInt();
    m_stats.deviceWsErrors = m_deviceStats.value(QStringLiteral("wsErrors")).toInt();
    /* 业务条件：设备上报已上传帧数时才更新序号显示（零基） */
    if (stats.contains(QStringLiteral("upFrames")))
    {
        m_lastSequence = qMax(0, m_deviceStats.value(QStringLiteral("upFrames")).toInt() - 1);
    }
    if (m_recording)
    {
        emitMetrics(false);
    }
}

/* 发 configure；forRecording 为真时成功后再建 WAV 并请求设备开始 (FB-347) */
void AudioRecordController::sendConfigure(int mode, bool forRecording)
{
    requestRpc(QStringLiteral("configure"), configureParams(mode), 5000,
               [this, mode, forRecording](bool ok, const QJsonObject &response)
               {
                   /* 业务条件：configure 被设备拒绝时按启动失败收尾 */
                   if (!ok)
                   {
                       const QString reason =
                           response.value(QStringLiteral("error")).toString().isEmpty()
                               ? QStringLiteral("configure 失败")
                               : response.value(QStringLiteral("error")).toString();
                       reportError(reason);
                       finishAction();
                       return;
                   }
                   m_mode = mode;
                   if (!forRecording)
                   {
                       finishAction();
                       return;
                   }
                   if (!openWavFile(mode))
                   {
                       finishAction();
                       return;
                   }
                   m_recording = true;
                   requestRpc(QStringLiteral("start_recording"), QJsonObject(), 5000,
                              [this](bool started, const QJsonObject &startResponse)
                              {
                                  /* 业务条件：设备没确认启动时丢弃刚建的空文件 (FB-348) */
                                  if (!started)
                                  {
                                      m_recording = false;
                                      closeWav(QStringLiteral("启动失败"));
                                      reportError(startResponse.value(QStringLiteral("error"))
                                                      .toString());
                                      finishAction();
                                      return;
                                  }
                                  if (m_cb.record)
                                  {
                                      m_cb.record(true, false, false);
                                  }
                                  finishAction();
                              });
               });
}

/* 开始录音：校验模式号后走 configure→建 WAV→start_recording (FB-346/347) */
void AudioRecordController::startRecording(int mode)
{
    if (!beginAction(QStringLiteral("开始")))
    {
        return;
    }
    /* 业务条件：只接受模式 1 与 2 */
    if (!kModeNames.contains(mode))
    {
        reportError(QStringLiteral("录音模式仅支持1或2"));
        finishAction();
        return;
    }
    m_mode = mode;
    sendConfigure(mode, true);
}

/* 停止录音：请求设备停止后出最终指标、关文件并回报完整性 (FB-350) */
void AudioRecordController::stopRecording()
{
    if (!beginAction(QStringLiteral("停止")))
    {
        return;
    }
    stopRecordingSteps([this]() { finishAction(); });
}

/* 停止录音的实际步骤；next 用于退出流程接着往下走 */
void AudioRecordController::stopRecordingSteps(const std::function<void()> &next)
{
    requestRpc(QStringLiteral("stop_recording"), QJsonObject(), 5000,
               [this, next](bool ok, const QJsonObject &response)
               {
                   /* 业务条件：设备确认停止才算完整收尾，否则只报错并保留文件 */
                   if (ok)
                   {
                       emitMetrics(true);
                   }
                   else
                   {
                       reportError(response.value(QStringLiteral("error")).toString());
                   }
                   m_recording = false;
                   closeWav(QStringLiteral("停止"));
                   if (ok && m_cb.record)
                   {
                       m_cb.record(false, m_stats.isComplete(), true);
                   }
                   if (next)
                   {
                       next();
                   }
               });
}

/* 退出：录音→播放→WS→设备服务顺序 (FB-306) */
void AudioRecordController::exitSession()
{
    if (!beginAction(QStringLiteral("退出")))
    {
        return;
    }
    /* 业务条件：正在录音时先按停止流程收尾，再继续退出 */
    if (m_recording)
    {
        stopRecordingSteps([this]() { exitStepSocket(); });
        return;
    }
    exitStepSocket();
}

/* 退出第二步：有 WS 时请求 exit_recording，错误留到收尾统一报 */
void AudioRecordController::exitStepSocket()
{
    if (!isConnected())
    {
        exitStepService();
        return;
    }
    requestRpc(QStringLiteral("exit_recording"), QJsonObject(), 5000,
               [this](bool ok, const QJsonObject &response)
               {
                   if (!ok)
                   {
                       m_exitError = response.value(QStringLiteral("error")).toString();
                   }
                   exitStepService();
               });
}

/* 退出第三步：关设备服务、关 WS 与 HTTP，最后按优先级报错 (FB-306/340) */
void AudioRecordController::exitStepService()
{
    disableDeviceService(2000, [this](bool ok, const QString &serviceError)
    {
        closeSocket();
        stopHttp();
        m_hasEndpoint = false;
        if (m_cb.connection)
        {
            m_cb.connection(QStringLiteral("已断开"));
        }
        /* 业务条件：设备服务关闭失败优先报，其次才是退出时的 WS 错误 */
        if (!ok && !serviceError.isEmpty())
        {
            reportError(serviceError);
        }
        else if (!m_exitError.isEmpty())
        {
            reportError(m_exitError);
        }
        m_exitError.clear();
        finishAction();
    });
}

/* 以 0x0FEE=0 关设备服务；只有本轮真开过才下发，避免把退出变成设备重启 */
void AudioRecordController::disableDeviceService(int timeoutMs,
                                                const std::function<void(bool, const QString &)> &done)
{
    if (!m_deviceEnabled)
    {
        done(true, QString());
        return;
    }
    m_deviceEnabled = false;
    m_rebootGuardUntilMs = m_clock.elapsed() + kDeviceRebootGuardMs;
    sendAt(kRecordEnableCmd, QByteArray(1, '\x00'), timeoutMs,
           [done](bool ok, const QByteArray &payload)
           {
               const bool closed = ok && payload.size() == 8 && quint8(payload.at(0)) == 0
                                   && quint8(payload.at(1)) == 0;
               /* 业务条件：回包不是「已关闭」时按关闭失败回报 */
               if (!closed)
               {
                   done(false, QStringLiteral("录音测试服务关闭失败"));
                   return;
               }
               done(true, QString());
           });
}

/* 建本轮录音文件并清零统计 (FB-351/352) */
bool AudioRecordController::openWavFile(int mode)
{
    openWav(mode);
    return m_wav.isOpen();
}

/* 按模式名建 wav 目录下的新文件，并播报路径 */
void AudioRecordController::openWav(int mode)
{
    closeWav(QStringLiteral("切换"));
    const QString directory = QDir(m_appDir).filePath(QStringLiteral("wav"));
    QDir().mkpath(directory);
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss_zzz"));
    m_wavPath = QDir(directory).filePath(
        QStringLiteral("%1_%2.wav").arg(stamp, kModeNames.value(mode)));
    QString error;
    if (!m_wav.open(m_wavPath, joytool::kSampleRate, joytool::kChannels,
                    joytool::kSampleWidth, &error))
    {
        reportError(QStringLiteral("WAV 创建失败：") + error);
        m_wavPath.clear();
        return;
    }
    m_aborted = false;
    m_startedAtMs = m_clock.elapsed();
    /* 记成负的节流窗口：第一帧指标必须立即发出去，不能让开头的 250ms 被吞掉 */
    m_lastMetricsAtMs = -kMetricsThrottleMs;
    m_stats.reset();
    m_deviceStats = QJsonObject{{QStringLiteral("upFrames"), 0},
                                {QStringLiteral("sequenceGaps"), 0},
                                {QStringLiteral("queueDrops"), 0},
                                {QStringLiteral("wsErrors"), 0}};
    m_lastSequence = -1;
    if (m_cb.fileOpened)
    {
        m_cb.fileOpened(m_wavPath);
    }
}

/* 关当前录音文件并播报路径、原因与完整性 (FB-362) */
void AudioRecordController::closeWav(const QString &reason)
{
    if (!m_wav.isOpen())
    {
        m_wavPath.clear();
        return;
    }
    QString error;
    m_wav.close(&error);
    /* 业务条件：关文件失败时本轮按不完整处理，和写盘失败同一口径 */
    if (!error.isEmpty())
    {
        m_stats.countIncomplete();
    }
    const QString path = m_wavPath;
    m_wavPath.clear();
    if (m_cb.fileClosed)
    {
        m_cb.fileClosed(path, reason, m_stats.isComplete());
    }
}

/* WS 收线程的入口：先过队列上限再消费，避免积压把内存撑爆 (FB-358) */
void AudioRecordController::enqueueWirePcm(const QByteArray &packet)
{
    /* 业务条件：待处理帧已到 512 帧上限时直接丢弃并计数，不反压设备 */
    if (m_pcmQueue.size() >= kPcmQueueMax)
    {
        m_stats.countIncomplete();
        return;
    }
    m_pcmQueue.append(packet);
    drainPcmQueue();
}

/* 把队列里的帧全部消费掉（本实现消费不阻塞，入队后立即清空） */
void AudioRecordController::drainPcmQueue()
{
    while (!m_pcmQueue.isEmpty())
    {
        consumeWirePcm(m_pcmQueue.takeFirst());
    }
}

/* 一帧线路 PCM：校验→抽双声道→写文件→累计电平统计 (FB-353/354/355/356) */
void AudioRecordController::consumeWirePcm(const QByteArray &packet)
{
    QByteArray stereo;
    /* 业务条件：空包或长度不是四个 16bit 采样组的整数倍时只记不完整 (FB-353) */
    if (!joytool::extractStereoFromWire(packet, &stereo))
    {
        m_stats.countIncomplete();
        emitMetrics(false);
        return;
    }
    /* 业务条件：没在录音或文件已关闭时收到的包一律丢弃并计数 (FB-354) */
    if (!m_recording || !m_wav.isOpen())
    {
        m_stats.countIncomplete();
        emitMetrics(false);
        return;
    }
    int writtenFrames = 0;
    QString error;
    /* 业务条件：写盘失败时报错并计入不完整，本轮不再判完整 (FB-357) */
    if (!m_wav.writeFrames(stereo, &writtenFrames, &error))
    {
        m_stats.countIncomplete();
        reportError(QStringLiteral("WAV 写入失败：") + error);
        return;
    }
    m_stats.addFrame(stereo);
    emitMetrics(false);
}

/* 发布录音指标快照：录音中最多 250ms 一次，force 时立即发 (FB-359/360) */
void AudioRecordController::emitMetrics(bool force)
{
    const qint64 now = m_clock.elapsed();
    /* 业务条件：未强制且距上次发布不足 250 毫秒时按节流丢弃 */
    if (!force && now - m_lastMetricsAtMs < kMetricsThrottleMs)
    {
        return;
    }
    m_lastMetricsAtMs = now;
    AudioPanel::RecordMetrics metrics;
    metrics.frames = m_stats.frames;
    metrics.pcmBytes = m_stats.pcmBytes;
    metrics.seconds = m_stats.seconds();
    /* 业务条件：还没有录音起点时速率按 0 显示，避免除零 */
    const double elapsedSeconds =
        m_startedAtMs > 0 ? qMax(0.001, (now - m_startedAtMs) / 1000.0) : 0.0;
    metrics.rate = elapsedSeconds > 0.0 ? m_stats.pcmBytes / elapsedSeconds : 0.0;
    metrics.sequence = m_lastSequence;
    metrics.gaps = m_stats.sequenceGaps;
    metrics.incomplete = m_stats.incompletePackets;
    metrics.httpBytes = m_http != nullptr ? m_http->downloadedBytes() : 0;
    metrics.peaks[0] = m_stats.peaks[0];
    metrics.peaks[1] = m_stats.peaks[1];
    metrics.rms[0] = m_stats.rms(0);
    metrics.rms[1] = m_stats.rms(1);
    metrics.clips[0] = m_stats.clipCounts[0];
    metrics.clips[1] = m_stats.clipCounts[1];
    metrics.queueDrops = m_stats.deviceQueueDrops;
    metrics.wsErrors = m_stats.deviceWsErrors;
    metrics.complete = m_stats.isComplete();
    if (m_cb.metrics)
    {
        m_cb.metrics(metrics);
    }
}

/* 串口掉线：释放 WS/HTTP、删本轮临时副本并报离线 (audio_record_controller.py:1640-1652) */
void AudioRecordController::handleDeviceDisconnect()
{
    closeSocket();
    stopHttp();
    /* 经裁决修复的偏离（FB-040）：源码掉线只停服务、把临时 16k 副本留到退出，属资源泄漏；这里一并删掉。 */
    cleanupConvertedWav();
    m_hasEndpoint = false;
    if (m_cb.wifi)
    {
        m_cb.wifi(QStringLiteral("ESP32 已离线"), QStringLiteral("--"));
    }
    if (m_cb.connection)
    {
        m_cb.connection(QStringLiteral("已断开"));
    }
}

}
