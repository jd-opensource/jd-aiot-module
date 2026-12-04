#pragma once

#include <QByteArray>
#include <QList>
#include <QObject>
#include <QString>

#include <functional>

#include "model/log_buffer.h"
#include "protocol/at.h"
#include "protocol/cias.h"
#include "transport/serial_session.h"

/*
 * 串口总线：界面面板与串口会话之间唯一的一层门面（lead 冻结的跨文件接口，实现由 serial-core 写）。
 * 职责：管串口工作线程、AT/CIAS 组帧下发、回包等待与超时、日志汇集与日志文件写入。
 * 线程：本对象与全部面板都在界面线程；串口读写在内部 QThread 里，跨线程只走信号。
 * 数据流向（箭头向右表示调用/数据方向）：
 *   面板 ─► writeAt/writeRaw ─► 会话线程 ─► 串口
 *   串口 ─► 会话线程切帧 ─► log()/atFrameReceived/ciasFrameReceived ─► 面板
 * 谁改这个头：接口已冻结，任何跨文件增删方法都要 lead 同意；实现细节归 serial-core。
 */
namespace pages
{
class SerialBus : public QObject
{
    Q_OBJECT

public:
    /* 回包回调：ok 为真时 frame 是回包帧，为假时 frame 无意义。 */
    using AtReplyHandler = std::function<void(bool ok, const protocol::AtFrame &frame)>;

    /* 构造总线：建日志缓冲、串口会话与工作线程，起日志文件写入。参数说明：parent 是父对象。 */
    explicit SerialBus(QObject *parent = nullptr);
    /* 析构：停工作线程、关日志文件，保证不留线程与句柄。 */
    ~SerialBus() override;

    /* 开始监视端口（对应界面「连接」）。参数说明：portName 端口名，baudText 波特率文本，
       resetOnConnect 是否需要连接时复位设备。返回 false 表示没启动（端口为空或已在监视）。 */
    bool startMonitor(const QString &portName, const QString &baudText, bool resetOnConnect);
    /* 停止监视并关端口（对应界面「断开」）。 */
    void stopMonitor();
    /* 是否已在监视（等待设备重连也算）。 */
    bool isMonitoring() const;
    /* 端口是否已经打开。 */
    bool isOpen() const;
    /* 当前端口名；未启动时是上次使用的值。 */
    QString portName() const;
    /* 当前生效的波特率；未启动时是上次使用的值。 */
    int baudRate() const;
    /* 切换切帧方式。参数说明：mode 见 transport::SerialFrameMode，US673 透传期用 CiasPassthrough。 */
    void setFrameMode(transport::SerialFrameMode mode);
    /* 单测用：换成假端口，之后的 startMonitor 不碰真实串口（端口必须活得比总线久）。
       参数说明：port 为 nullptr 表示恢复真实串口。 */
    void setPortOverride(transport::BytePort *port);

    /* 原样写出字节。参数说明：bytes 要写的字节，logTx 为真时记一行 PC-TX。
       返回 false 表示端口没开或写失败。 */
    bool writeRaw(const QByteArray &bytes, bool logTx = true);
    /* 组一帧 AT 帧写出。参数说明：commandId 命令字，payload 负载，logTx 为真时记一行 PC-TX。
       返回 false 表示没写出去。 */
    bool writeAt(quint16 commandId, const QByteArray &payload = QByteArray(), bool logTx = true);
    /* 组一帧 CIAS 帧写出。参数说明：commandId 命令字，payload 负载。返回 false 表示没写出去。 */
    bool writeCias(quint16 commandId, const QByteArray &payload = QByteArray());

    /* 异步请求：发一帧 AT 请求，等 requestCommandId|0x8000 的回包，最多等 timeoutMs 毫秒，只回调一次。
       context 用来防悬空：回调前 context 已销毁就丢弃这次回调。返回请求号，0 表示没发出去。 */
    quint64 sendAtRequest(quint16 requestCommandId, const QByteArray &payload, int timeoutMs,
                          QObject *context, const AtReplyHandler &handler);
    /* 同步请求：语义同上但阻塞到回包或超时。参数说明：frameOut 非空时写回回包帧。
       只允许在非界面线程调用（面板把一整段序列放到子线程跑时用）。 */
    bool sendAtAndWait(quint16 requestCommandId, const QByteArray &payload, int timeoutMs,
                       protocol::AtFrame *frameOut);
    /* 取消一条还没回包的请求，它的回调会以 ok=false 触发一次。参数说明：requestId 是 sendAtRequest 的返回值。 */
    void cancelRequest(quint64 requestId);

    /* 记一行日志：进缓冲、推给日志视图、写日志文件。参数说明：level 等级，text 原文。 */
    void log(joytool::LogLevel level, const QString &text);
    /* 日志缓冲，日志视图直接读它取可见行。 */
    joytool::LogBuffer *logBuffer() const;
    /* 打开日志文件追加写。参数说明：path 文件路径。返回 false 表示打不开。 */
    bool openLogFile(const QString &path);
    /* 关闭日志文件；重复调用安全。 */
    void closeLogFile();
    /* 当前日志文件路径，空表示没开。 */
    QString logFilePath() const;

    /* ESP-IDF 工程根，编译/烧录按钮用。 */
    QString projectRoot() const;
    /* 设置工程根。参数说明：root 是绝对路径。 */
    void setProjectRoot(const QString &root);

signals:
    /* 会话状态变了。参数说明：state 是新状态。 */
    void stateChanged(transport::SerialState state);
    /* 端口打开成功（掉线重连成功也发）。参数说明：portName 端口名，baudRate 波特率。 */
    void connected(const QString &portName, int baudRate);
    /* 端口掉线。 */
    void disconnected();
    /* 端口打不开，正在等设备上线。参数说明：portName 端口名。 */
    void waitingForPort(const QString &portName);
    /* 收到一整帧 AT 回包（未匹配到请求的也会发，面板可自行按命令字处理）。 */
    void atFrameReceived(const protocol::AtFrame &frame);
    /* 收到一整帧 CIAS 回包（透传模式）。 */
    void ciasFrameReceived(const protocol::CiasFrame &frame);
    /* 日志文件开/关变了。参数说明：path 新路径，空表示已关闭。 */
    void logFileChanged(const QString &path);
    /* 有日志被容量上限淘汰。参数说明：dropped 累计淘汰行数。 */
    void droppedCountChanged(int dropped);

private:
    /* 把工作线程里的会话事件接到本对象；构造末尾调一次。
       私有实现（允许新增，公有方法与信号不动）：会话在工作线程，事件必须排队回界面线程再改状态。 */
    void wireSession();

    /* 私有实现放在 .cpp：允许 serial-core 自由增删，不影响跨文件接口。 */
    class Impl;
    Impl *m_impl = nullptr;
};
}
