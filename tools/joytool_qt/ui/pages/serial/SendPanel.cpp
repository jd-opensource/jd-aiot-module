#include "pages/serial/SendPanel.h"

#include <QCheckBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QTimer>
#include <QVBoxLayout>

#include "model/command_table.h"
#include "model/log_buffer.h"
#include "pages/serial/SerialBus.h"

/*
 * 发送面板：自由发送 + 命令表循环发送（逐行延时，随时可停）。
 * 数据流向（箭头向右表示调用/数据方向）：
 *   发送按钮/回车 ─► sendUserData ─► SerialBus::writeRaw ─► 串口线程
 *   循环 ─► QTimer(行延时) ─► sendUserData 逐行 ─► 表尾回到第一行
 * 基线：FB-123、FB-125..FB-130、FB-132..FB-138。
 */
namespace pages
{
namespace
{
/* HEX 输入里允许出现的分隔符：空格与逗号都忽略 (serial_page.py:3259)。 */
const QRegularExpression &separatorPattern()
{
    static const QRegularExpression pattern(QStringLiteral("[\\s,]+"));
    return pattern;
}

/* 大写字字节文本，对齐 Python 的 payload.hex(" ").upper()。 */
QString hexUpper(const QByteArray &bytes)
{
    return QString::fromLatin1(bytes.toHex(' ')).toUpper();
}
}

/*
 * 解析发送内容。参数：data 原始输入，isHex 是否十六进制，appendCrlf 文本是否追加 \r\n，
 * bytes 解析结果，error 失败原因。返回：true 表示解析成功。
 */
bool parseSendData(const QString &data, bool isHex, bool appendCrlf, QByteArray *bytes,
                   QString *error)
{
    if (!isHex)
    {
        QByteArray text = data.toUtf8();
        /* 业务条件：只有文本模式才追加行尾，HEX 模式永远不追加 (serial_page.py:3265-3267)。 */
        if (appendCrlf)
        {
            text += "\r\n";
        }
        *bytes = text;
        return true;
    }
    QString compact = data;
    compact.remove(separatorPattern());
    /* 业务条件：去掉分隔符后没有内容，Python 抛「空数据」(serial_page.py:3260-3261)。 */
    if (compact.isEmpty())
    {
        *error = QStringLiteral("空数据");
        return false;
    }
    /* 业务条件：十六进制位数是奇数，凑不成整字节 (serial_page.py:3262-3263)。 */
    if (compact.size() % 2 != 0)
    {
        *error = QStringLiteral("HEX 位数为奇数");
        return false;
    }
    /* 业务条件：出现非十六进制字符，bytes.fromhex 同样会抛错 (serial_page.py:3264)。 */
    if (!QRegularExpression(QStringLiteral("^[0-9A-Fa-f]+$")).match(compact).hasMatch())
    {
        *error = QStringLiteral("HEX 含非法字符");
        return false;
    }
    *bytes = QByteArray::fromHex(compact.toLatin1());
    return true;
}

/*
 * 发送类入口的挡下原因。参数：activity 当前占用状态。返回：提示文案，空串表示可以发。
 */
QString sendBlockText(PortActivityFlags activity)
{
    /* 业务条件：录音控制会抢同命令字的回包，优先挡下 (serial_page.py:3897-3899)。 */
    if (activity.testFlag(PortActivityFlag::Recording))
    {
        return QStringLiteral("!! 录音控制进行中，无法手动发送 AT");
    }
    /* 业务条件：US673 透传升级占着同一个口，暂停其它发送 (serial_page.py:3271-3273)。 */
    if (activity.testFlag(PortActivityFlag::Upgrade))
    {
        return QStringLiteral("!! US673 串口烧录进行中, 暂停其它发送");
    }
    /* 业务条件：产测流程正在收发 0F0x 命令，暂停其它发送 (serial_page.py:3274-3276)。 */
    if (activity.testFlag(PortActivityFlag::Factory))
    {
        return QStringLiteral("!! 产测进行中, 暂停其它发送");
    }
    return QString();
}

/*
 * 循环发送入口的挡下原因。参数：activity 当前占用状态。返回：提示文案，空串表示可以起循环。
 */
QString loopBlockText(PortActivityFlags activity)
{
    /* 业务条件：产测进行中不许起循环 (serial_page.py:3940-3941)。 */
    if (activity.testFlag(PortActivityFlag::Factory))
    {
        return QStringLiteral("!! 产测进行中, 无法启动循环发送");
    }
    /* 业务条件：录音控制进行中不许起循环 (serial_page.py:3948-3950)。 */
    if (activity.testFlag(PortActivityFlag::Recording))
    {
        return QStringLiteral("!! 录音控制进行中，无法启动循环发送");
    }
    return QString();
}

namespace
{
/* 当前占用状态：写者只有 DebugPanel（值来自 SerialPage），默认没人占用。 */
PortActivityFlags currentActivity = PortActivityFlag::None;
}

/*
 * 记下当前占用状态。参数：activity 新的占用状态。返回：无。
 */
void setPortActivity(PortActivityFlags activity)
{
    currentActivity = activity;
}

/*
 * 当前占用状态。参数：无。返回：占用状态。
 */
PortActivityFlags portActivity()
{
    return currentActivity;
}

/*
 * 发一次用户数据。参数：bus 串口总线，data 原始输入，isHex 十六进制，appendCrlf 文本追加 \r\n。
 * 返回：true 表示字节已经写进串口。
 */
bool sendUserData(SerialBus *bus, const QString &data, bool isHex, bool appendCrlf)
{
    /* 业务条件：别的任务占着串口时不发，只提示（顺序同 serial_page.py:3270-3279）。 */
    const QString blocked = sendBlockText(portActivity());
    if (!blocked.isEmpty())
    {
        if (bus != nullptr)
        {
            bus->log(joytool::LogLevel::Monitor, blocked);
        }
        return false;
    }
    /* 业务条件：串口没开就不发，只提示一句 (serial_page.py:3277-3279)。 */
    if (bus == nullptr || !bus->isOpen())
    {
        if (bus != nullptr)
        {
            bus->log(joytool::LogLevel::Monitor, QStringLiteral("!! 未连接, 无法发送"));
        }
        return false;
    }
    QByteArray bytes;
    QString error;
    /* 业务条件：内容解析失败就不发，并把原始输入回显出来 (serial_page.py:3282-3284)。 */
    if (!parseSendData(data, isHex, appendCrlf, &bytes, &error))
    {
        bus->log(joytool::LogLevel::Monitor,
                 QStringLiteral("!! 数据解析失败: %1  [%2]").arg(error, data));
        return false;
    }
    /* 总线的 PC-TX 行要按模式回显：HEX 显示大写十六进制，文本显示原文 (serial_page.py:3290)，
       所以这里关掉总线自带的十六进制回显，由下面按模式补一行。 */
    if (!bus->writeRaw(bytes, false))
    {
        bus->log(joytool::LogLevel::Monitor, QStringLiteral("!! 发送失败: 写串口失败"));
        return false;
    }
    bus->log(joytool::LogLevel::Monitor,
             QStringLiteral("PC-TX> ") + (isHex ? hexUpper(bytes) : data));
    return true;
}

/*
 * 构造发送面板。参数：bus 串口总线，table 命令表，parent 父控件。返回：无。
 */
SendPanel::SendPanel(SerialBus *bus, CommandTable *table, QWidget *parent)
    : QWidget(parent)
    , m_bus(bus)
    , m_table(table)
{
    setObjectName(QStringLiteral("sendPanel"));

    QVBoxLayout *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);
    layout->addWidget(buildFreeSendRow());
    layout->addWidget(buildLoopRow());

    m_loopTimer = new QTimer(this);
    m_loopTimer->setSingleShot(true);
    connect(m_loopTimer, &QTimer::timeout, this, &SendPanel::sendNextLoopRow);
    updateLoopControls();
}

/*
 * 循环是否在跑。参数：无。返回：true 表示正在逐行循环发送。
 */
bool SendPanel::isLoopRunning() const
{
    return m_loopRunning;
}

/*
 * 造自由发送行。参数：无。返回：输入框 + HEX/加\r\n 开关 + 发送/停止循环按钮。
 */
QWidget *SendPanel::buildFreeSendRow()
{
    QWidget *row = new QWidget(this);
    row->setObjectName(QStringLiteral("freeSendRow"));
    QHBoxLayout *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    QLabel *title = new QLabel(QStringLiteral("串口发送"), row);
    title->setObjectName(QStringLiteral("sendPanelTitle"));
    layout->addWidget(title);

    m_freeEdit = new QLineEdit(row);
    m_freeEdit->setObjectName(QStringLiteral("freeSendEdit"));
    m_freeEdit->setPlaceholderText(QStringLiteral("要发送的十六进制或文本"));
    layout->addWidget(m_freeEdit, 1);

    m_hexCheck = new QCheckBox(QStringLiteral("HEX"), row);
    m_hexCheck->setObjectName(QStringLiteral("freeSendHexCheck"));
    m_hexCheck->setChecked(true);    /* 默认 HEX 模式 (serial_page.py:597) */
    layout->addWidget(m_hexCheck);

    m_crlfCheck = new QCheckBox(QStringLiteral("加\\r\\n"), row);
    m_crlfCheck->setObjectName(QStringLiteral("freeSendCrlfCheck"));
    m_crlfCheck->setChecked(false);  /* 默认不追加 CRLF (serial_page.py:598) */
    layout->addWidget(m_crlfCheck);

    m_sendButton = new QPushButton(QStringLiteral("发送"), row);
    m_sendButton->setObjectName(QStringLiteral("freeSendButton"));
    layout->addWidget(m_sendButton);

    connect(m_sendButton, &QPushButton::clicked, this, &SendPanel::sendFree);
    connect(m_freeEdit, &QLineEdit::returnPressed, this, &SendPanel::sendFree);
    return row;
}

/*
 * 造循环发送行。参数：无。返回：提示文字 + 循环按钮的行控件。
 */
QWidget *SendPanel::buildLoopRow()
{
    QWidget *row = new QWidget(this);
    row->setObjectName(QStringLiteral("loopSendRow"));
    QHBoxLayout *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    QLabel *hint = new QLabel(QStringLiteral("勾选「循环」列反复发"), row);
    hint->setObjectName(QStringLiteral("loopSendHint"));
    hint->setProperty("faint", true);
    layout->addWidget(hint);
    layout->addStretch(1);

    m_loopButton = new QPushButton(QStringLiteral("循环发送"), row);
    m_loopButton->setObjectName(QStringLiteral("loopSendButton"));
    layout->addWidget(m_loopButton);

    connect(m_loopButton, &QPushButton::clicked, this, &SendPanel::toggleLoop);
    return row;
}

/*
 * 发自由输入框的内容。参数：无。返回：无。
 */
void SendPanel::sendFree()
{
    sendUserData(m_bus, m_freeEdit->text(), m_hexCheck->isChecked(), m_crlfCheck->isChecked());
}

/*
 * 起停循环。参数：无。返回：无。
 */
void SendPanel::toggleLoop()
{
    /* 业务条件：已经在跑，这个按钮就是「停止循环」。 */
    if (m_loopRunning)
    {
        stopLoop();
        return;
    }
    startLoop();
}

/*
 * 停循环（对外入口）。参数：无。返回：无。
 */
void SendPanel::stopLoop()
{
    stopLoopInternal(true);
}

/*
 * 起循环。参数：无。返回：false 表示没起（未连接或没有可发的行）。
 */
bool SendPanel::startLoop()
{
    /* 业务条件：产测/录音进行中不许起循环 (serial_page.py:3940-3950)。 */
    const QString blocked = loopBlockText(portActivity());
    if (!blocked.isEmpty())
    {
        m_bus->log(joytool::LogLevel::Monitor, blocked);
        return false;
    }
    /* 业务条件：串口没开不许起循环 (serial_page.py:3952-3953)。 */
    if (!m_bus->isOpen())
    {
        m_bus->log(joytool::LogLevel::Monitor, QStringLiteral("!! 未连接, 无法循环发送"));
        return false;
    }
    /* 业务条件：一行「循环勾选且数据非空」的都没有，提示后不起循环 (serial_page.py:3973-3975)。 */
    const int first = nextLoopIndex(0);
    if (first < 0)
    {
        m_bus->log(joytool::LogLevel::Monitor, QStringLiteral("!! 无勾选'循环'的命令, 已停止"));
        return false;
    }
    m_loopRunning = true;
    m_loopIndex = first;
    updateLoopControls();
    emit loopRunningChanged(true);
    sendNextLoopRow();
    return true;
}

/*
 * 停循环。参数：announce 为真时写停止提示。返回：无。
 */
void SendPanel::stopLoopInternal(bool announce)
{
    m_loopTimer->stop();
    const bool wasRunning = m_loopRunning;
    m_loopRunning = false;
    m_loopIndex = -1;
    updateLoopControls();
    /* 业务条件：真的停过一次才发通知与提示，避免没跑时反复点也刷屏 (serial_page.py:2836)。 */
    if (wasRunning)
    {
        emit loopRunningChanged(false);
        if (announce)
        {
            m_bus->log(joytool::LogLevel::Monitor, QStringLiteral("=== 循环发送已停止 ==="));
        }
    }
}

/*
 * 发下一行并排下一次。参数：无。返回：无。
 */
void SendPanel::sendNextLoopRow()
{
    /* 业务条件：循环已经被停掉（或从未开始），这次定时回调直接作废。 */
    if (!m_loopRunning)
    {
        return;
    }
    CommandRow row;
    /* 业务条件：行号越界或这行读不出来，说明表在循环期间被删改了，停下来最稳。 */
    if (!m_table->rowAt(m_loopIndex, &row))
    {
        stopLoopInternal(true);
        return;
    }
    sendUserData(m_bus, row.data, row.hex, false);
    /* 行间隔按该行「延时 ms」走，负数按 0；延时期间随时可被停止按钮打断 (serial_page.py:3969-3970)。 */
    const int delay = qMax(0, row.delayMs);
    m_loopIndex = nextLoopIndex(m_loopIndex + 1);
    /* 业务条件：已是最后一行，下一轮从表头的第一行重新开始。 */
    if (m_loopIndex < 0)
    {
        m_loopIndex = nextLoopIndex(0);
    }
    if (m_loopIndex < 0)
    {
        stopLoopInternal(true);
        return;
    }
    m_loopTimer->start(delay);
}

/*
 * 找下一个可发循环行。参数：from 起始下标。返回：行号，找不到返回 -1。
 */
int SendPanel::nextLoopIndex(int from) const
{
    const int total = m_table->count();
    for (int index = qMax(0, from); index < total; ++index)
    {
        CommandRow row;
        /* 业务条件：只发「循环」勾选且数据非空的行 (serial_page.py:3966-3967)。 */
        if (m_table->rowAt(index, &row) && row.loop && !row.data.trimmed().isEmpty())
        {
            return index;
        }
    }
    return -1;
}

/*
 * 刷新循环按钮。参数：无。返回：无。
 */
void SendPanel::updateLoopControls()
{
    m_loopButton->setText(m_loopRunning ? QStringLiteral("停止循环") : QStringLiteral("循环发送"));
}
}
