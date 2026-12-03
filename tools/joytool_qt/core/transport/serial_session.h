#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QTimer>

#include "protocol/at.h"
#include "protocol/cias.h"
#include "transport/byte_port.h"

// 串口会话：管「打开端口 → 读字节切帧 → 掉线按 1.0 秒重连」这条链路。
// 打开时先把 DTR/RTS 都置低（连接、断开都不复位设备），勾选复位才按端口 VID 走两条时序。
// 线程约束：可以被 moveToThread，内部只有 QTimer、不开线程；读回调里只做有界读取和切帧，
// 对外结果全部走信号，任何界面操作都不在这里做。
//
// start ──► 打开端口 ──失败──► 等待重连(每 1.0 秒，提示只发一次)
//             └─成功─► 复位时序(可选) ──► 已打开 ──► 读字节 ──► 文本行 / AT 帧 / CIAS 帧
//                                          └─读失败──► 已断开 ──► 立即重试一次

namespace transport
{
// 串口会话的三态，与基线「未打开 / 已打开 / 已断开等待重连」对应。
enum class SerialState
{
    Closed,       // 没在监视
    WaitingPort,  // 已在监视但端口没开，正按 1.0 秒重试
    Open          // 端口已打开，正在收数据
};

// 收到的字节怎么切：普通页面按「文本行 + AT 回包帧」切，US673 透传期按 CIAS 帧切。
enum class SerialFrameMode
{
    AtAndText,        // 文本日志行 + AT 回包帧
    CiasPassthrough   // 只有裸 CIAS 二进制帧
};

class SerialSession : public QObject
{
    Q_OBJECT

public:
    explicit SerialSession(QObject *parent = nullptr);
    ~SerialSession() override;

    // 注入串口端口；会话不接管所有权，端口必须活得比会话久。重复设置会换掉旧的。
    void setPort(BytePort *port);
    // 设置连接时是否先复位设备（对应界面「连接时复位」开关）。
    void setResetOnConnect(bool on);
    bool resetOnConnect() const;
    // 设置切帧方式。参数说明：mode 见 SerialFrameMode。
    void setFrameMode(SerialFrameMode mode);
    // 开始监视。参数说明：portName 是下拉框里的端口名，baudText 是波特率输入框文本。
    // 返回 false 表示没启动（端口为空，或已经在监视）；波特率填错按 115200 打开。
    bool start(const QString &portName, const QString &baudText);
    // 停止监视并关闭端口。
    void stop();
    SerialState state() const;
    // 当前生效的波特率；未启动时是上次使用的值。
    int baudRate() const;
    QString portName() const;

signals:
    // 状态变化。参数说明：state 是新状态。
    void stateChanged(transport::SerialState state);
    // 端口打开成功（掉线重连成功也会再发一次）。参数说明：portName 端口名，baudRate 波特率。
    void connected(const QString &portName, int baudRate);
    // 端口掉线（读失败）。掉线后会话会自己重连，不需要调用方再调 start。
    void disconnected();
    // 端口打不开，正在等待设备上线。参数说明：portName 端口名。
    void waitingForPort(const QString &portName);
    // 一条设备文本日志。参数说明：line 已去掉行尾与颜色码。
    void textLine(const QString &line);
    // 一整帧 AT 回包。参数说明：frame 已拆好的命令字与负载。
    void atFrame(const protocol::AtFrame &frame);
    // 一整帧 CIAS 帧（透传模式）。参数说明：frame 含命令字与负载。
    void ciasFrame(const protocol::CiasFrame &frame);
    // 工具自身提示文案（连接、断开、等待、未选端口），文案逐字对齐 Python 源码。
    void message(const QString &text);

private:
    // 尝试打开一次端口；成功走 openPortSucceeded，失败走 enterWaitingState。
    void tryOpenPort();
    // 打开成功后的公共处理：先置低控制线，再按需复位。
    void openPortSucceeded();
    // 复位时序开始：按 VID 选原生口或普通桥，并置起始控制线。
    void beginResetSequence();
    // 复位时序推进一格；由复位定时器触发。
    void advanceResetSequence();
    void advanceNativeReset();
    void advanceClassicReset();
    // 复位结束，进入已打开状态。
    void finishResetSequence();
    // 进入已打开状态：清缓冲、发已连接事件、起读轮询。
    void enterOpenState();
    // 端口没开：置等待状态，提示只发一次，并按 1.0 秒排下一次重试。
    void enterWaitingState();
    // 读一次端口：只有可读字节才取，最多 kSerialMaxReadBytes 个。
    void drainPort();
    // 把字节喂给对应切帧器并派发事件。
    void feedBytes(const QByteArray &bytes);
    // 读失败回调：关端口、发掉线事件，然后立刻再试一次。
    void onReadFailed(const QString &reason);

    BytePort *m_port = nullptr;                  // 注入的端口，不接管所有权
    QString m_portName;                          // 当前要连的端口名
    int m_baudRate = 0;                          // 当前生效的波特率
    bool m_resetOnConnect = false;               // 是否在连接时复位设备
    bool m_resetNative = false;                  // 复位走原生口时序还是普通桥时序
    int m_resetStep = 0;                         // 复位时序走到第几步
    bool m_waitingAnnounced = false;             // 等待设备提示是否已经发过
    SerialState m_state = SerialState::Closed;   // 当前状态
    SerialFrameMode m_frameMode = SerialFrameMode::AtAndText;  // 当前切帧方式
    QTimer m_retryTimer;                         // 重连定时器，1.0 秒一次
    QTimer m_pollTimer;                          // 无数据轮询，间隔取端口读超时
    QTimer m_resetTimer;                         // 复位时序步进
    protocol::AtStreamSplitter m_atSplitter;     // AT/文本混流切分器
    protocol::CiasStreamSplitter m_ciasSplitter; // CIAS 帧切分器
};
}

Q_DECLARE_METATYPE(protocol::AtFrame)
Q_DECLARE_METATYPE(protocol::CiasFrame)
Q_DECLARE_METATYPE(transport::SerialState)
