#include "pages/serial/SerialBus.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QMetaObject>
#include <QPointer>
#include <QSemaphore>
#include <QThread>
#include <QTimer>

#include <functional>
#include <memory>

#include "model/log_buffer.h"
#include "model/paths.h"
#include "transport/qserial_port_port.h"

/*
 * 串口总线：界面与串口之间的唯一门面（对外行为见 SerialBus.h）。
 * 数据流向（箭头向右表示调用/数据方向）：
 *   面板 ─► writeAt/writeRaw ─► runInWorker ─► 工作线程里的端口 ─► 串口
 *   串口 ─► SerialSession ─► textLine/atFrame/message ─► 界面线程的排队槽 ─► LogBuffer + 日志文件
 *   sendAtRequest ─► 请求表 + 超时定时器 ─► 收到「请求命令字|0x8000」 ─► 回调一次
 * 线程：本对象、日志缓冲、日志文件都在界面线程；会话与串口对象在自建的 QThread 里（见 SerialWorkerThread）。
 */
namespace pages
{
namespace
{
/* 日志单文件 20MB 上限、另留 10 个备份 (serial_page.py:47-48)。 */
constexpr qint64 kLogMaxBytes = 20 * 1024 * 1024;
constexpr int kLogBackupCount = 10;
/* 同步请求等回包时比请求超时多等的余量：让请求表自己的超时先收尾，避免两条路径都判失败。 */
constexpr int kWaitSlackMs = 1000;
/* 默认波特率 (serial_page.py:46 DEFAULT_BAUD)。 */
constexpr int kDefaultBaud = 115200;

/* 日志时间戳 HH:MM:SS.mmm，对齐 Python _now_hms_ms (serial_page.py:269-274)。 */
QString nowHmsMs()
{
    return QDateTime::currentDateTime().toString(QStringLiteral("hh:mm:ss.zzz"));
}

/* 大写字字节文本，对齐 Python 的 payload.hex(" ").upper() (serial_page.py:1775、3290)。 */
QString hexBytes(const QByteArray &bytes)
{
    return QString::fromLatin1(bytes.toHex(' ')).toUpper();
}

/* 本次监视的日志文件路径：程序目录 logs/serial-<时间戳>.log (serial_page.py:2559-2564)。 */
QString sessionLogPath()
{
    const QString dir = QDir(paths::appDir()).filePath(QStringLiteral("logs"));
    QDir().mkpath(dir);
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    return QDir(dir).filePath(QStringLiteral("serial-%1.log").arg(stamp));
}

/* 工作线程：run() 里先建会话与端口，再进事件循环。
   会话内部的 QTimer 是普通成员、没有父对象，moveToThread 搬不走它们，
   必须在线程自己的事件循环里构造，否则定时器会落回界面线程。 */
class SerialWorkerThread : public QThread
{
public:
    std::function<void()> setup;   /* 线程启动后跑一次的建对象动作 */

protected:
    /* 先建对象再起事件循环：之后投递的排队调用都能被处理。 */
    void run() override
    {
        if (setup)
        {
            setup();
        }
        exec();
    }
};

/* 一条还没回包的 AT 请求。 */
struct PendingRequest
{
    quint16 replyAid = 0;               /* 等待的回包命令字 = 请求命令字 | 0x8000 */
    QPointer<QObject> context;          /* 防悬空对象；为空且 guarded 为真表示接收方已销毁 */
    bool guarded = false;               /* 调用方给了 context，回调前要查它是否还活着 */
    SerialBus::AtReplyHandler handler;  /* 结果回调，最多调一次 */
};
}

/* 私有实现：串口线程、会话、端口、请求表与日志文件都收在这里，头文件只留一个指针。 */
class SerialBus::Impl
{
public:
    /* 建工作线程，并在线程里建好会话与真实串口；返回时 session 已可用。 */
    void startWorker();
    /* 停会话（关串口）、退线程、销毁线程里的对象。 */
    void stopWorker();
    /* 在会话线程里跑一段动作；调用方就是会话线程时直接跑，避免排队等自己。 */
    void runInWorker(const std::function<void()> &job);
    /* 在当前端口上写字节。返回 false 表示端口没开或写失败。 */
    bool writePort(const QByteArray &bytes);
    /* 把一行写进日志文件；超 20MB 先轮转。 */
    void appendToLogFile(joytool::LogLevel level, const QString &text);
    /* 超上限时把当前文件挪成 .1、备份整体后移，再重开空文件。 */
    void rotateLogFile();
    /* 找等待这个回包命令字的请求并收尾；没有匹配就什么也不做。 */
    void matchReply(const protocol::AtFrame &frame);
    /* 收尾一条请求：摘出请求表并回调一次；接收方已销毁时只摘不回调。 */
    void finishRequest(quint64 requestId, bool ok, const protocol::AtFrame &frame);

    joytool::LogBuffer buffer;              /* 日志行存储，日志视图直接读它 */
    SerialWorkerThread *thread = nullptr;   /* 串口工作线程，活到总线析构 */
    transport::SerialSession *session = nullptr;     /* 串口会话，活在工作线程 */
    transport::QSerialPortPort *realPort = nullptr;  /* 真实串口，活在工作线程 */
    transport::BytePort *port = nullptr;             /* 当前生效端口：真实口或单测假口 */
    QString portName;                                /* 当前/上次监视的端口名 */
    int baudRate = kDefaultBaud;                     /* 当前生效波特率 */
    bool monitoring = false;                         /* 是否已启动监视（含掉线等待） */
    transport::SerialState state = transport::SerialState::Closed;  /* 最近一次会话状态 */
    QFile logFile;                                   /* 当前日志文件，未打开时无效 */
    QString logFilePath;                             /* 当前日志文件路径，空表示没开 */
    QMap<quint64, PendingRequest> pending;           /* 还没回包的 AT 请求，按请求号升序 */
    quint64 nextRequestId = 1;                       /* 下一个请求号；0 表示没发出去 */
    int droppedCount = 0;                            /* 上次上报的淘汰行数，用于去重 */
    QString projectRoot;                             /* 编译/烧录用的 ESP-IDF 工程根 */
};

/*
 * 建工作线程与线程内对象。参数：无。返回：无；返回时 session 与 realPort 已可用。
 */
void SerialBus::Impl::startWorker()
{
    thread = new SerialWorkerThread;
    thread->setObjectName(QStringLiteral("serialWorker"));
    QSemaphore built;
    thread->setup = [this, &built]()
    {
        realPort = new transport::QSerialPortPort;
        session = new transport::SerialSession;
        session->setPort(realPort);
        port = realPort;
        built.release();
    };
    thread->start();
    /* 会话建完才能往下走：后面所有投递都靠 session 指针，构造期等它不会死锁。 */
    built.acquire();
}

/*
 * 停线程。参数：无。返回：无；返回后会话与端口都已销毁。
 */
void SerialBus::Impl::stopWorker()
{
    if (thread == nullptr)
    {
        return;
    }
    /* 先让会话停下并关串口，再退线程，最后销毁线程里的对象。 */
    if (session != nullptr)
    {
        runInWorker([this]()
        {
            session->stop();
        });
    }
    thread->quit();
    thread->wait();
    delete session;
    delete realPort;
    session = nullptr;
    realPort = nullptr;
    port = nullptr;
    delete thread;
    thread = nullptr;
}

/*
 * 在会话线程里跑一段动作。参数：job 要跑的动作。返回：无；阻塞到动作跑完。
 */
void SerialBus::Impl::runInWorker(const std::function<void()> &job)
{
    if (session == nullptr)
    {
        return;
    }
    /* 业务条件：调用方就是会话线程（会话自己的回调里），直接跑，排队会自己等自己。 */
    if (QThread::currentThread() == session->thread())
    {
        job();
        return;
    }
    QMetaObject::invokeMethod(session, job, Qt::BlockingQueuedConnection);
}

/*
 * 写字节。参数：bytes 要写的字节。返回：true 表示端口开着且写成功。
 */
bool SerialBus::Impl::writePort(const QByteArray &bytes)
{
    if (port == nullptr)
    {
        return false;
    }
    bool written = false;
    /* 端口住在会话线程：写也必须在那里做，否则会跨线程碰 QSerialPort。 */
    runInWorker([this, &bytes, &written]()
    {
        written = port->isOpen() && port->writeBytes(bytes) >= 0;
    });
    return written;
}

/*
 * 写一行日志文件。参数：level 等级，text 原文。返回：无。
 */
void SerialBus::Impl::appendToLogFile(joytool::LogLevel level, const QString &text)
{
    if (!logFile.isOpen())
    {
        return;
    }
    rotateLogFile();
    /* 工具自身提示在文件里带「>>> 」前缀，设备行不带 (serial_page.py:2759-2760、2910-2911)。 */
    const QString prefix = (level == joytool::LogLevel::Monitor) ? QStringLiteral(" >>> ")
                                                                : QStringLiteral(" ");
    const QString line = QStringLiteral("[%1]%2%3\n").arg(nowHmsMs(), prefix, text);
    logFile.write(line.toUtf8());
}

/*
 * 按 20MB 上限轮转日志文件。参数：无。返回：无；文件名不变，旧内容挪到 .1..n。
 */
void SerialBus::Impl::rotateLogFile()
{
    if (logFile.size() < kLogMaxBytes)
    {
        return;
    }
    const QString path = logFile.fileName();
    logFile.close();
    /* 备份整体后移一格，最旧的丢掉；备份数对齐 Python RotatingFileHandler (serial_page.py:47-48)。 */
    QFile::remove(path + QStringLiteral(".%1").arg(kLogBackupCount));
    for (int index = kLogBackupCount - 1; index >= 1; --index)
    {
        const QString target = path + QStringLiteral(".%1").arg(index + 1);
        QFile::remove(target);
        QFile::rename(path + QStringLiteral(".%1").arg(index), target);
    }
    QFile::remove(path + QStringLiteral(".1"));
    QFile::rename(path, path + QStringLiteral(".1"));
    logFile.open(QIODevice::WriteOnly | QIODevice::Append);
}

/*
 * 匹配回包。参数：frame 收到的整帧回包。返回：无；命中第一条同命令字的请求。
 */
void SerialBus::Impl::matchReply(const protocol::AtFrame &frame)
{
    for (auto it = pending.begin(); it != pending.end(); ++it)
    {
        /* 业务条件：回包命令字等于请求命令字或上 0x8000 才算这条请求的回包（固件约定）。 */
        if (it->replyAid != frame.commandId)
        {
            continue;
        }
        finishRequest(it.key(), true, frame);
        return;
    }
}

/*
 * 收尾一条请求。参数：requestId 请求号，ok 是否成功，frame 回包帧。返回：无。
 */
void SerialBus::Impl::finishRequest(quint64 requestId, bool ok, const protocol::AtFrame &frame)
{
    if (!pending.contains(requestId))
    {
        return;
    }
    const PendingRequest entry = pending.take(requestId);
    /* 业务条件：调用方给了接收方对象但它已经销毁，这次结果没有意义，也不能碰它的成员。 */
    if (entry.guarded && entry.context.isNull())
    {
        return;
    }
    entry.handler(ok, frame);
}

/*
 * 构造总线。参数：parent 父对象。返回：无。
 */
SerialBus::SerialBus(QObject *parent)
    : QObject(parent)
    , m_impl(new Impl)
{
    m_impl->projectRoot = paths::defaultProjectRoot(paths::appDir());
    m_impl->startWorker();
    wireSession();
}

/*
 * 析构总线。参数：无。返回：无；不在析构里留线程与文件句柄。
 */
SerialBus::~SerialBus()
{
    /* 顺序固定：先停会话（关串口）→ 退线程 → 最后关日志文件，保证停止提示已经写进文件。 */
    m_impl->stopWorker();
    /* 会话的停止提示是排队送来的：先把发给本对象的事件送完，最后一行才写得进文件。 */
    QCoreApplication::sendPostedEvents(this, QEvent::MetaCall);
    closeLogFile();
    delete m_impl;
}

/*
 * 把会话事件接到本对象。参数：无。返回：无。
 */
void SerialBus::wireSession()
{
    transport::SerialSession *session = m_impl->session;
    /* 会话在工作线程：这些连接都是排队投递，落到界面线程再改缓冲、再发本对象的信号。 */
    connect(session, &transport::SerialSession::stateChanged, this, [this](transport::SerialState state)
    {
        m_impl->state = state;
        emit stateChanged(state);
    });
    connect(session, &transport::SerialSession::connected, this, [this](const QString &name, int baud)
    {
        m_impl->portName = name;
        m_impl->baudRate = baud;
        emit connected(name, baud);
    });
    connect(session, &transport::SerialSession::disconnected, this, &SerialBus::disconnected);
    connect(session, &transport::SerialSession::waitingForPort, this, &SerialBus::waitingForPort);
    connect(session, &transport::SerialSession::message, this, [this](const QString &text)
    {
        log(joytool::LogLevel::Monitor, text);
    });
    connect(session, &transport::SerialSession::textLine, this, [this](const QString &line)
    {
        log(joytool::parseLogLevel(line), line);
    });
    connect(session, &transport::SerialSession::atFrame, this, [this](const protocol::AtFrame &frame)
    {
        m_impl->matchReply(frame);
        emit atFrameReceived(frame);
    });
    connect(session, &transport::SerialSession::ciasFrame, this, &SerialBus::ciasFrameReceived);
}

/*
 * 开始监视。参数：portName 端口名，baudText 波特率文本，resetOnConnect 是否复位设备。
 * 返回：false 表示没启动（端口为空或已在监视）。
 */
bool SerialBus::startMonitor(const QString &portName, const QString &baudText, bool resetOnConnect)
{
    const QString wanted = portName.trimmed();
    if (wanted.isEmpty() || m_impl->monitoring)
    {
        return false;
    }
    /* 先开日志文件再开串口，对齐 Python 的 _start 顺序 (serial_page.py:2532-2533)。 */
    if (!openLogFile(sessionLogPath()))
    {
        log(joytool::LogLevel::Monitor, QStringLiteral("!! 打开日志文件失败"));
    }
    m_impl->portName = wanted;
    bool started = false;
    m_impl->runInWorker([this, wanted, baudText, resetOnConnect, &started]()
    {
        m_impl->session->setResetOnConnect(resetOnConnect);
        started = m_impl->session->start(wanted, baudText);
    });
    if (!started)
    {
        closeLogFile();
        return false;
    }
    m_impl->monitoring = true;
    return true;
}

/*
 * 停止监视。参数：无。返回：无；关串口并释放日志文件句柄。
 */
void SerialBus::stopMonitor()
{
    const bool wasClosed = (m_impl->state == transport::SerialState::Closed);
    m_impl->runInWorker([this]()
    {
        m_impl->session->stop();
    });
    m_impl->monitoring = false;
    /* 会话已经在未打开状态时不会再发停止提示，这里补一条，保证每次断开都有该行 (serial_page.py:2555)。 */
    if (wasClosed)
    {
        log(joytool::LogLevel::Monitor, QStringLiteral("=== 已停止监视 ==="));
    }
    /* 停止提示是排队送来的：先把发给本对象的事件送完，再关文件，否则这行写不进文件。 */
    QCoreApplication::sendPostedEvents(this, QEvent::MetaCall);
    closeLogFile();
}

/*
 * 是否在监视。参数：无。返回：true 表示用户点了连接且没点断开（含掉线等待）。
 */
bool SerialBus::isMonitoring() const
{
    return m_impl->monitoring;
}

/*
 * 端口是否已打开。参数：无。返回：true 表示串口真的开着。
 */
bool SerialBus::isOpen() const
{
    return m_impl->state == transport::SerialState::Open;
}

/*
 * 当前端口名。参数：无。返回：当前/上次监视的端口名，未启动时可能为空。
 */
QString SerialBus::portName() const
{
    return m_impl->portName;
}

/*
 * 当前波特率。参数：无。返回：当前生效波特率，未启动时是上次使用的值。
 */
int SerialBus::baudRate() const
{
    return m_impl->baudRate;
}

/*
 * 切切帧方式。参数：mode 切帧方式。返回：无。
 */
void SerialBus::setFrameMode(transport::SerialFrameMode mode)
{
    m_impl->runInWorker([this, mode]()
    {
        m_impl->session->setFrameMode(mode);
    });
}

/*
 * 换端口实现（单测用）。参数：port 假端口，nullptr 恢复真实串口。返回：无。
 */
void SerialBus::setPortOverride(transport::BytePort *port)
{
    transport::BytePort *target = (port != nullptr) ? port : m_impl->realPort;
    m_impl->runInWorker([this, target]()
    {
        m_impl->port = target;
        m_impl->session->setPort(target);
    });
}

/*
 * 原样写字节。参数：bytes 要写的字节，logTx 为真时记一行 PC-TX。返回：false 表示端口没开或写失败。
 */
bool SerialBus::writeRaw(const QByteArray &bytes, bool logTx)
{
    if (bytes.isEmpty() || !isOpen())
    {
        return false;
    }
    if (!m_impl->writePort(bytes))
    {
        return false;
    }
    /* 发出去了才记 PC-TX 行，格式对齐 Python 的 _log_tx (serial_page.py:1775、3290)。
       发送面板要按 HEX/文本模式回显，自己记更准，就传 logTx=false 把这一行让给它。 */
    if (logTx)
    {
        log(joytool::LogLevel::Monitor, QStringLiteral("PC-TX> %1").arg(hexBytes(bytes)));
    }
    return true;
}

/*
 * 组一帧 AT 写出。参数：commandId 命令字，payload 负载，logTx 为真时记一行 PC-TX。
 * 返回：false 表示没写出去。
 */
bool SerialBus::writeAt(quint16 commandId, const QByteArray &payload, bool logTx)
{
    return writeRaw(protocol::buildAtFrame(commandId, payload), logTx);
}

/*
 * 组一帧 CIAS 写出。参数：commandId 命令字，payload 负载。返回：false 表示没写出去。
 * 透传帧不记 PC-TX 行：Python 的 _lota_* 直写串口、不打发送日志 (serial_page.py:5009)。
 */
bool SerialBus::writeCias(quint16 commandId, const QByteArray &payload)
{
    if (!isOpen())
    {
        return false;
    }
    return m_impl->writePort(protocol::buildCiasFrame(commandId, payload));
}

/*
 * 异步 AT 请求。参数：requestCommandId 请求命令字，payload 负载，timeoutMs 超时，
 * context 防悬空对象，handler 回调。返回：请求号，0 表示没发出去。
 */
quint64 SerialBus::sendAtRequest(quint16 requestCommandId, const QByteArray &payload, int timeoutMs,
                                 QObject *context, const AtReplyHandler &handler)
{
    if (!isOpen() || !handler)
    {
        return 0;
    }
    const quint64 requestId = m_impl->nextRequestId++;
    if (requestId == 0)
    {
        return 0;
    }
    PendingRequest entry;
    entry.replyAid = static_cast<quint16>(requestCommandId | 0x8000);
    entry.context = context;
    entry.guarded = (context != nullptr);
    entry.handler = handler;
    m_impl->pending.insert(requestId, entry);
    if (!writeAt(requestCommandId, payload))
    {
        m_impl->pending.remove(requestId);
        return 0;
    }
    QTimer::singleShot(timeoutMs, this, [this, requestId]()
    {
        m_impl->finishRequest(requestId, false, protocol::AtFrame());
    });
    return requestId;
}

/*
 * 同步 AT 请求（只允许子线程调）。参数：requestCommandId 请求命令字，payload 负载，
 * timeoutMs 超时，frameOut 回包输出。返回：true 表示收到回包。
 */
bool SerialBus::sendAtAndWait(quint16 requestCommandId, const QByteArray &payload, int timeoutMs,
                              protocol::AtFrame *frameOut)
{
    /* 业务条件：界面线程调这个会等自己投递的回包，直接拒绝，免得界面卡死。 */
    if (QThread::currentThread() == thread() || !isOpen())
    {
        return false;
    }
    /* 请求要登记在界面线程（回包与超时都在那里），登记完再写帧，避免回包抢在登记前面。 */
    struct WaitState
    {
        QSemaphore done;              /* 有结果后释放，唤醒等待方 */
        bool ok = false;              /* 是否收到回包 */
        protocol::AtFrame frame;      /* 收到的回包帧 */
    };
    const auto state = std::make_shared<WaitState>();
    QMetaObject::invokeMethod(this, [this, requestCommandId, payload, timeoutMs, state]()
    {
        const quint64 requestId = sendAtRequest(requestCommandId, payload, timeoutMs, nullptr,
                                                [state](bool ok, const protocol::AtFrame &frame)
                                                {
                                                    state->ok = ok;
                                                    state->frame = frame;
                                                    state->done.release();
                                                });
        if (requestId == 0)
        {
            state->done.release();
        }
    }, Qt::QueuedConnection);
    if (!state->done.tryAcquire(1, timeoutMs + kWaitSlackMs))
    {
        return false;
    }
    if (frameOut != nullptr)
    {
        *frameOut = state->frame;
    }
    return state->ok;
}

/*
 * 取消请求。参数：requestId 请求号。返回：无；回调以 ok=false 触发一次。
 */
void SerialBus::cancelRequest(quint64 requestId)
{
    m_impl->finishRequest(requestId, false, protocol::AtFrame());
}

/*
 * 记一行日志。参数：level 等级，text 原文。返回：无。
 */
void SerialBus::log(joytool::LogLevel level, const QString &text)
{
    m_impl->buffer.append(level, text);
    m_impl->appendToLogFile(level, text);
    /* 业务条件：淘汰计数变了才发信号，日志视图的标签不必每行都刷。 */
    if (m_impl->buffer.droppedCount() != m_impl->droppedCount)
    {
        m_impl->droppedCount = m_impl->buffer.droppedCount();
        emit droppedCountChanged(m_impl->droppedCount);
    }
}

/*
 * 日志缓冲。参数：无。返回：缓冲指针，活得比总线短。
 */
joytool::LogBuffer *SerialBus::logBuffer() const
{
    return &m_impl->buffer;
}

/*
 * 打开日志文件追加写。参数：path 文件路径。返回：false 表示打不开。
 */
bool SerialBus::openLogFile(const QString &path)
{
    closeLogFile();
    const QFileInfo info(path);
    QDir().mkpath(info.absolutePath());
    m_impl->logFile.setFileName(path);
    if (!m_impl->logFile.open(QIODevice::WriteOnly | QIODevice::Append))
    {
        m_impl->logFile.setFileName(QString());
        return false;
    }
    m_impl->logFilePath = path;
    emit logFileChanged(path);
    return true;
}

/*
 * 关闭日志文件。参数：无。返回：无；重复调用安全。
 */
void SerialBus::closeLogFile()
{
    if (!m_impl->logFile.isOpen())
    {
        return;
    }
    m_impl->logFile.flush();
    m_impl->logFile.close();
    m_impl->logFilePath.clear();
    emit logFileChanged(QString());
}

/*
 * 当前日志文件路径。参数：无。返回：路径，空表示没开。
 */
QString SerialBus::logFilePath() const
{
    return m_impl->logFilePath;
}

/*
 * 工程根。参数：无。返回：编译/烧录用的 ESP-IDF 工程根。
 */
QString SerialBus::projectRoot() const
{
    return m_impl->projectRoot;
}

/*
 * 设工程根。参数：root 绝对路径。返回：无。
 */
void SerialBus::setProjectRoot(const QString &root)
{
    m_impl->projectRoot = root;
}
}
