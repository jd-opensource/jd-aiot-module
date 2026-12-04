#include "pages/serial/XmodePanel.h"

#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollBar>
#include <QSplitter>
#include <QStringList>
#include <QTime>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <chrono>
#include <iterator>
#include <utility>

#include "model/paths.h"
#include "pages/serial/ConnectionBar.h"
#include "transport/qserial_port_port.h"
#include "widgets/controls.h"
#include "widgets/theme.h"

/*
 * MCU 升级页：第二路串口、六个故障注入按钮、XMODEM 接收进度与四色日志。
 * 数据流向（箭头向右表示调用/数据方向）：
 *   打开串口 ─► startReceiving ─► XmodemReceiver::start ─► onTick ─► poll
 *   poll ─► milestone/logLine/packetStored/finished ─► 日志 / 写盘 / finishReceiving
 *   六个故障按钮 ─► XmodemFaults ─► pushFaults ─► 状态机在对应环节注入
 * 基线：FB-171..FB-203。
 */
namespace pages
{
namespace
{
/* 状态机推进与进度刷新节拍，对齐 Python REFRESH_MS=20 (serial_page.py:56)。 */
constexpr int kTickIntervalMs = 20;
/* 接收日志行数上限 (serial_page.py:50)。 */
constexpr int kMaxLogLines = 1500;
/* 波特率填错时按 115200 打开 (serial_page.py:4232-4234)。 */
constexpr int kFallbackBaudRate = 115200;
/* 波特率候选五项 (serial_page.py:4084-4086)。 */
const QStringList kBaudChoices = {
    QStringLiteral("115200"), QStringLiteral("230400"), QStringLiteral("460800"),
    QStringLiteral("921600"), QStringLiteral("1000000"),
};
/* 两个下拉的最小宽度，按 Python width=14/9 折算，避免文案被裁。 */
constexpr int kPortBoxMinWidth = 90;
constexpr int kBaudBoxMinWidth = 100;

/* 故障按钮的控件名与初始文字，顺序与 pushFaults 的六个开关一致 (serial_page.py:4102-4117)。 */
struct FaultButtonSpec
{
    const char *objectName;   // 控件名，单测按它找按钮
    const char *text;         // 初始文字
};
const FaultButtonSpec kFaultButtonSpecs[] = {
    {"xfaultCanButton", "CAN 中止"},
    {"xfaultDropAckButton", "丢 ACK 至超时"},
    {"xfaultPidRebootButton", "MCU 重启/PID 干扰"},
    {"xfaultEotNackButton", "EOT 首次 NACK"},
    {"xfaultEotNoAckButton", "EOT 不 ACK"},
    {"xfaultNackButton", "下一包 NACK"},
};

/* 造字段说明文字，对象名统一成 xmodeCaption，方便一处改样式。 */
QLabel *captionLabel(const QString &text, QWidget *parent)
{
    QLabel *label = new QLabel(text, parent);
    label->setObjectName(QStringLiteral("xmodeCaption"));
    return label;
}

/* 造带对象名的普通按钮：单测按对象名找控件，所以名字在这里一次给全。 */
QPushButton *plainButton(const QString &text, const char *objectName, QWidget *parent)
{
    QPushButton *button = new QPushButton(text, parent);
    button->setObjectName(QString::fromLatin1(objectName));
    return button;
}

/* 四色等级到主题 token 的映射：ok 用 I、warn 用 W、err 用 E、mon 用工具提示色。 */
QString logColor(transport::XmodemLogLevel level)
{
    switch (level)
    {
    case transport::XmodemLogLevel::Ok:
        return widgets::theme::levelColor(QStringLiteral("I"));
    case transport::XmodemLogLevel::Warn:
        return widgets::theme::levelColor(QStringLiteral("W"));
    case transport::XmodemLogLevel::Err:
        return widgets::theme::levelColor(QStringLiteral("E"));
    case transport::XmodemLogLevel::Monitor:
        return widgets::theme::monColor();
    }
    return widgets::theme::monColor();
}

/* 单调毫秒时钟：状态机的 0.5s/1.0s 节拍只关心差值，不关心墙上时间。 */
qint64 monotonicMs()
{
    const auto sinceEpoch = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(sinceEpoch).count();
}
}

/*
 * 构造 MCU 升级页。参数：parent 父控件。返回：无。
 */
XmodePanel::XmodePanel(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("xmodePanel"));
    m_logsDir = QDir(paths::appDir()).filePath(QStringLiteral("logs"));
    m_ownPort = new transport::QSerialPortPort(this);
    m_port = m_ownPort;
    m_fwFile = new QFile(this);
    initReceiver();

    m_tickTimer = new QTimer(this);
    m_tickTimer->setInterval(kTickIntervalMs);
    connect(m_tickTimer, &QTimer::timeout, this, &XmodePanel::onTick);

    QVBoxLayout *layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 12, 16, 16);
    layout->setSpacing(10);
    QSplitter *split = new QSplitter(Qt::Vertical, this);
    split->setObjectName(QStringLiteral("xmodeSplitter"));
    split->setChildrenCollapsible(false);
    split->addWidget(buildSerialCard());
    split->addWidget(buildReceiveCard());
    split->setStretchFactor(0, 0);
    split->setStretchFactor(1, 1);
    /* 上半只按内容高度铺开，多出来的高度留给日志 (serial_page.py:4054-4056)。 */
    split->setSizes({240, 560});
    layout->addWidget(split, 1);

    refreshPorts();
    updatePortControls(false, QString(), kFallbackBaudRate);
    setStatusText(QStringLiteral("就绪  (0 包 / 0 字节)"));
    setFaultButtonsEnabled(false);
}

/*
 * 造接收状态机并接上界面：发字节、取回包、取当前时间三个回调都指向本页。
 * 参数：无。返回：无。
 */
void XmodePanel::initReceiver()
{
    auto sendBytes = [this](const QByteArray &bytes)
    {
        sendToPort(bytes);
    };
    auto takeBytes = [this]()
    {
        return takeFromPort();
    };
    auto nowMs = []
    {
        return monotonicMs();
    };
    m_receiver = new transport::XmodemReceiver(sendBytes, takeBytes, nowMs, this);
    wireReceiver();
    wirePort();
}

/*
 * 析构 MCU 升级页。参数：无。返回：无；先停接收再关文件与串口。
 */
XmodePanel::~XmodePanel()
{
    m_tickTimer->stop();
    closeOutputFile();
    m_port->closePort();
}

/*
 * 造上半卡片：标题行（端口状态标签）、端口与波特率行、六个故障按钮。参数：无。返回：卡片控件。
 */
QWidget *XmodePanel::buildSerialCard()
{
    widgets::Card *card = new widgets::Card(QStringLiteral("card"), QStringLiteral("border_soft"), this);
    card->setObjectName(QStringLiteral("xmodeSerialCard"));
    QVBoxLayout *layout = new QVBoxLayout(card);
    layout->setContentsMargins(12, 10, 12, 10);
    layout->setSpacing(8);
    layout->addLayout(buildSerialHead(card));
    layout->addLayout(buildPortRow(card));
    buildFaultButtons(layout);
    return card;
}

/*
 * 造上半卡片的标题行：标题与右侧端口状态标签。参数：card 承载它的卡片。返回：装好的横向布局。
 */
QHBoxLayout *XmodePanel::buildSerialHead(QWidget *card)
{
    QHBoxLayout *head = new QHBoxLayout;
    head->addWidget(new widgets::SectionTitle(QStringLiteral("MCU 串口 (第二路独立串口)"),
                                              QStringLiteral("card"), card));
    head->addStretch(1);
    m_portStateLabel = new QLabel(card);
    m_portStateLabel->setObjectName(QStringLiteral("xportStateLabel"));
    head->addWidget(m_portStateLabel);
    return head;
}

/*
 * 造第二路串口的端口/波特率/开关按钮行。参数：card 承载它的卡片。返回：装好的横向布局。
 */
QHBoxLayout *XmodePanel::buildPortRow(QWidget *card)
{
    QHBoxLayout *row = new QHBoxLayout;
    row->addWidget(captionLabel(QStringLiteral("端口"), card));
    m_portBox = new QComboBox(card);
    m_portBox->setObjectName(QStringLiteral("xportComboBox"));
    m_portBox->setEditable(false);   /* 只读下拉，只能选不能手输 (serial_page.py:4077-4078) */
    m_portBox->setMinimumWidth(kPortBoxMinWidth);
    row->addWidget(m_portBox);
    QPushButton *refreshButton = plainButton(QStringLiteral("刷新"), "xrefreshPortsButton", card);
    row->addWidget(refreshButton);
    row->addWidget(captionLabel(QStringLiteral("波特率"), card));
    m_baudBox = new QComboBox(card);
    m_baudBox->setObjectName(QStringLiteral("xbaudComboBox"));
    m_baudBox->setEditable(true);
    m_baudBox->addItems(kBaudChoices);
    m_baudBox->setCurrentText(QStringLiteral("115200"));
    m_baudBox->setMinimumWidth(kBaudBoxMinWidth);
    row->addWidget(m_baudBox);
    m_openButton = plainButton(QStringLiteral("打开串口"), "xopenPortButton", card);
    row->addWidget(m_openButton);
    m_stopButton = plainButton(QStringLiteral("停止接收"), "xstopReceiveButton", card);
    m_stopButton->setEnabled(false);
    row->addWidget(m_stopButton);
    row->addStretch(1);

    connect(refreshButton, &QPushButton::clicked, this, &XmodePanel::refreshPorts);
    connect(m_openButton, &QPushButton::clicked, this, &XmodePanel::togglePort);
    connect(m_stopButton, &QPushButton::clicked, this, &XmodePanel::stopReceiving);
    return row;
}

/*
 * 造六个故障注入按钮：一行 3 个、两行排满。参数：cardLayout 上半卡片的纵向布局。返回：无。
 */
void XmodePanel::buildFaultButtons(QVBoxLayout *cardLayout)
{
    QGridLayout *grid = new QGridLayout;
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(8);
    grid->setVerticalSpacing(4);
    QLabel *caption = new QLabel(QStringLiteral("异常模拟"), nullptr);
    caption->setObjectName(QStringLiteral("xmodeCaption"));
    grid->addWidget(caption, 0, 0, 2, 1);

    for (int index = 0; index < static_cast<int>(std::size(kFaultButtonSpecs)); ++index)
    {
        const FaultButtonSpec &spec = kFaultButtonSpecs[index];
        QPushButton *button = new QPushButton(QString::fromUtf8(spec.text), nullptr);
        button->setObjectName(QString::fromLatin1(spec.objectName));
        button->setEnabled(false);   /* 进 XMODEM 阶段前六个按钮全灰 (serial_page.py:4113-4114) */
        grid->addWidget(button, index / 3, 1 + index % 3);
        m_faultButtons.append(button);
    }
    grid->setColumnStretch(4, 1);
    cardLayout->addLayout(grid);

    connect(m_faultButtons.at(0), &QPushButton::clicked, this, &XmodePanel::onFaultCanAbort);
    connect(m_faultButtons.at(1), &QPushButton::clicked, this, &XmodePanel::onFaultDropAck);
    connect(m_faultButtons.at(2), &QPushButton::clicked, this, &XmodePanel::onFaultPidReboot);
    connect(m_faultButtons.at(3), &QPushButton::clicked, this, &XmodePanel::onFaultEotNackOnce);
    connect(m_faultButtons.at(4), &QPushButton::clicked, this, &XmodePanel::onFaultEotNoAck);
    connect(m_faultButtons.at(5), &QPushButton::clicked, this, &XmodePanel::onFaultNackNext);
}

/*
 * 造下半卡片：日志标题行、进度条与状态行、四色日志框。参数：无。返回：卡片控件。
 */
QWidget *XmodePanel::buildReceiveCard()
{
    widgets::Card *card = new widgets::Card(QStringLiteral("card"), QStringLiteral("border_soft"), this);
    card->setObjectName(QStringLiteral("xmodeReceiveCard"));
    QVBoxLayout *layout = new QVBoxLayout(card);
    layout->setContentsMargins(12, 10, 12, 12);
    layout->setSpacing(8);

    QHBoxLayout *head = new QHBoxLayout;
    QLabel *title = new QLabel(QStringLiteral("XModem 接收日志"), card);
    title->setObjectName(QStringLiteral("xmodeLogTitle"));
    title->setFont(widgets::theme::uiFont(widgets::theme::FS_MD, true));
    head->addWidget(title);
    head->addStretch(1);
    QPushButton *openDirButton = plainButton(QStringLiteral("打开 logs 目录"), "xopenLogsDirButton", card);
    head->addWidget(openDirButton);
    layout->addLayout(head);
    QHBoxLayout *statRow = new QHBoxLayout;
    m_progressBar = new QProgressBar(card);
    m_progressBar->setObjectName(QStringLiteral("xreceiveProgressBar"));
    m_progressBar->setRange(0, 100);
    m_progressBar->setValue(0);
    m_progressBar->setTextVisible(false);
    statRow->addWidget(m_progressBar, 1);
    m_statusLabel = new QLabel(QStringLiteral("就绪  (0 包 / 0 字节)"), card);
    m_statusLabel->setObjectName(QStringLiteral("xreceiveStatusLabel"));
    statRow->addWidget(m_statusLabel);
    layout->addLayout(statRow);

    m_logView = new QPlainTextEdit(card);
    m_logView->setObjectName(QStringLiteral("xreceiveLog"));
    m_logView->setReadOnly(true);
    /* 超过 1500 行由 Qt 从头部裁掉，行为同 Python 的 _xlog_put (serial_page.py:4281-4293)。 */
    m_logView->setMaximumBlockCount(kMaxLogLines);
    m_logView->setFont(widgets::theme::monoFont(widgets::theme::FS_BASE));
    layout->addWidget(m_logView, 1);

    connect(openDirButton, &QPushButton::clicked, this, &XmodePanel::openLogsDirectory);
    return card;
}

/*
 * 把状态机的五条信号接到界面。参数：无。返回：无。
 */
void XmodePanel::wireReceiver()
{
    connect(m_receiver, &transport::XmodemReceiver::milestone, this, [this](const QString &text)
    {
        appendReceiveLog(transport::XmodemLogLevel::Ok, text);
    });
    connect(m_receiver, &transport::XmodemReceiver::logLine, this, &XmodePanel::appendReceiveLog);
    connect(m_receiver, &transport::XmodemReceiver::faultButtonsEnabled, this, [this]()
    {
        setFaultButtonsEnabled(true);
    });
    connect(m_receiver, &transport::XmodemReceiver::packetStored, this, &XmodePanel::onPacketStored);
    connect(m_receiver, &transport::XmodemReceiver::finished, this, &XmodePanel::finishReceiving);
}

/*
 * 把第二路串口的读失败信号接到界面。参数：无。返回：无。
 */
void XmodePanel::wirePort()
{
    connect(m_port, &transport::BytePort::readFailed, this, &XmodePanel::onPortReadFailed);
}

/*
 * 单测注入第二路串口。参数：port 假端口，不接管所有权。返回：无。
 */
void XmodePanel::setBytePort(transport::BytePort *port)
{
    /* 业务条件：空指针或同一个端口时不用重接信号。 */
    if (port == nullptr || port == m_port)
    {
        return;
    }
    disconnect(m_port, nullptr, this, nullptr);
    m_port = port;
    wirePort();
}

/*
 * 单测改输出目录。参数：dir 目录路径，空串表示程序目录下 logs。返回：无。
 */
void XmodePanel::setLogsDir(const QString &dir)
{
    m_logsDir = dir.isEmpty() ? QDir(paths::appDir()).filePath(QStringLiteral("logs")) : dir;
}

/*
 * 本轮输出文件路径。参数：无。返回：绝对路径，没开始接收时为空串。
 */
QString XmodePanel::outputFilePath() const
{
    return m_filePath;
}

/*
 * 重新枚举本机串口。参数：无。返回：无；列表非空且当前没选时选第一个 (serial_page.py:4214-4218)。
 */
void XmodePanel::refreshPorts()
{
    const QStringList ports = listSerialPorts();
    m_portBox->clear();
    m_portBox->addItems(ports);
    /* 业务条件：枚举到端口且下拉当前为空才默认选第一个，用户已选的保持不动。 */
    if (!ports.isEmpty() && m_portBox->currentText().isEmpty())
    {
        m_portBox->setCurrentText(ports.first());
    }
}

/*
 * 「打开串口」一键切换。参数：无。返回：无。
 */
void XmodePanel::togglePort()
{
    /* 业务条件：端口已经开着，这个按钮的含义变成「关闭串口」(serial_page.py:4220-4224)。 */
    if (m_port != nullptr && m_port->isOpen())
    {
        closePort();
        return;
    }
    openPort();
}

/*
 * 打开第二路串口，成功后自动进入接收。参数：无。返回：无。
 */
void XmodePanel::openPort()
{
    const QString portName = m_portBox->currentText().trimmed();
    /* 业务条件：没选端口时只记一行错误，不尝试打开 (serial_page.py:4227-4230)。 */
    if (portName.isEmpty())
    {
        appendReceiveLog(transport::XmodemLogLevel::Err, QStringLiteral("!! 未选择端口"));
        return;
    }
    bool baudOk = false;
    int baudRate = m_baudBox->currentText().toInt(&baudOk);
    /* 业务条件：波特率不是整数时回落 115200。 */
    if (!baudOk)
    {
        baudRate = kFallbackBaudRate;
    }
    /* 业务条件：端口不存在或被别的程序占用时只记日志，不改按钮与状态 (serial_page.py:4243-4245)。 */
    if (!m_port->openPort(portName, baudRate))
    {
        appendReceiveLog(transport::XmodemLogLevel::Err,
                         QStringLiteral("!! 打开 %1 失败: 端口不可用或已被占用").arg(portName));
        return;
    }
    /* 打开后先把 DTR/RTS 置低，避免拉复位把对端 MCU 重启 (serial_page.py:4240-4241)。 */
    m_port->setDtr(false);
    m_port->setRts(false);
    updatePortControls(true, portName, baudRate);
    appendReceiveLog(transport::XmodemLogLevel::Monitor,
                     QStringLiteral("=== 已打开 %1 @ %2, 自动进入接收 ===").arg(portName).arg(baudRate));
    startReceiving();
}

/*
 * 关第二路串口；正在接收时先按中止收尾。参数：无。返回：无。
 */
void XmodePanel::closePort()
{
    /* 业务条件：还在接收就先取消这一轮，日志与状态行由 finishReceiving 写 (serial_page.py:4253-4257)。 */
    if (m_running)
    {
        appendReceiveLog(transport::XmodemLogLevel::Warn, QStringLiteral("=== 停止接收并关闭串口 ==="));
        m_receiver->cancel();
    }
    m_tickTimer->stop();
    m_running = false;
    closeOutputFile();
    if (m_port != nullptr)
    {
        m_port->closePort();
    }
    updatePortControls(false, QString(), kFallbackBaudRate);
    m_stopButton->setEnabled(false);
    setFaultButtonsEnabled(false);
    resetFaults();
}

/*
 * 「停止接收」：等价于停接收加关串口 (serial_page.py:4327-4330)。参数：无。返回：无。
 */
void XmodePanel::stopReceiving()
{
    /* 业务条件：串口没打开时点这个按钮不做任何事。 */
    if (m_port == nullptr || !m_port->isOpen())
    {
        return;
    }
    closePort();
}

/*
 * 在程序目录下建 logs 并交给资源管理器打开 (serial_page.py:4272-4278)。参数：无。返回：无。
 */
void XmodePanel::openLogsDirectory()
{
    QDir logsDir(m_logsDir);
    /* 业务条件：目录不存在先建，建不出来就记一条失败。 */
    if (!logsDir.exists() && !logsDir.mkpath(QStringLiteral(".")))
    {
        appendReceiveLog(transport::XmodemLogLevel::Err,
                         QStringLiteral("!! 打开目录失败: 无法创建 %1").arg(m_logsDir));
        return;
    }
    /* 业务条件：系统拒绝打开（无资源管理器/无权限）时同样记失败。 */
    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(logsDir.absolutePath())))
    {
        appendReceiveLog(transport::XmodemLogLevel::Err,
                         QStringLiteral("!! 打开目录失败: %1").arg(logsDir.absolutePath()));
    }
}

/*
 * 建 logs 目录并创建本轮输出文件。参数：无。返回：true 表示文件已可写；失败时已写过日志。
 */
bool XmodePanel::openOutputFile()
{
    QDir logsDir(m_logsDir);
    /* 业务条件：logs 目录建不出来时按失败收尾。 */
    if (!logsDir.exists() && !logsDir.mkpath(QStringLiteral(".")))
    {
        appendReceiveLog(transport::XmodemLogLevel::Err,
                         QStringLiteral("!! 创建文件失败: 无法创建 %1").arg(m_logsDir));
        return false;
    }
    m_filePath = logsDir.filePath(
        QStringLiteral("mcu_fw_%1.bin")
            .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss"))));
    m_fwFile->setFileName(m_filePath);
    /* 业务条件：文件打不开（目录只读、被占用）同样按失败收尾 (serial_page.py:4409-4414)。 */
    if (!m_fwFile->open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        appendReceiveLog(transport::XmodemLogLevel::Err,
                         QStringLiteral("!! 创建文件失败: %1").arg(m_fwFile->errorString()));
        return false;
    }
    return true;
}

/*
 * 启动一轮接收。参数：无。返回：无；串口没开或文件建不出来时只收尾不开跑。
 */
void XmodePanel::startReceiving()
{
    if (m_running)
    {
        return;
    }
    /* 业务条件：串口没打开时不许起接收 (serial_page.py:4299-4301)。 */
    if (m_port == nullptr || !m_port->isOpen())
    {
        appendReceiveLog(transport::XmodemLogLevel::Err, QStringLiteral("!! 串口未打开"));
        return;
    }
    /* 先起一轮把包数/字节数清零，后面开文件失败也能按「0 包」收尾。 */
    m_receiver->start();
    m_running = true;
    m_stopButton->setEnabled(true);
    if (!openOutputFile())
    {
        m_receiver->cancel();
        return;
    }
    resetFaults();
    m_progressBar->setValue(0);
    setStatusText(QStringLiteral("等待 ESP32 发起 OTA…  (0 包 / 0 字节)"));
    appendReceiveLog(transport::XmodemLogLevel::Monitor,
                     QStringLiteral("=== 接收就绪 → %1 ===").arg(QFileInfo(m_filePath).fileName()));
    appendReceiveLog(transport::XmodemLogLevel::Monitor,
                     QStringLiteral("等待 ESP32 发 WRITE_OTA_START(0x0801)…"));
    m_tickTimer->start();
}

/*
 * 一轮结束：更新进度与状态行、复位按钮，按成败写日志 (serial_page.py:4352-4368)。
 * 参数：ok 为 true 表示正常收完。返回：无。
 */
void XmodePanel::finishReceiving(bool ok)
{
    m_running = false;
    m_tickTimer->stop();
    closeOutputFile();
    m_stopButton->setEnabled(false);
    setFaultButtonsEnabled(false);
    resetFaults();
    const transport::XmodemStats stats = m_receiver->stats();
    const QString summary = QStringLiteral("%1 包 / %2 字节").arg(stats.packets).arg(stats.bytes);
    /* 业务条件：失败（用户停止、对端 CAN、超时、读失败）走中止收尾，进度条停在当前值。 */
    if (!ok)
    {
        setStatusText(QStringLiteral("接收中止 %1").arg(summary));
        appendReceiveLog(transport::XmodemLogLevel::Err,
                         QStringLiteral("=== 接收中止: 已收 %1 ===").arg(summary));
        return;
    }
    m_progressBar->setValue(100);
    setStatusText(QStringLiteral("接收完成 %1").arg(summary));
    appendReceiveLog(transport::XmodemLogLevel::Ok,
                     QStringLiteral("=== 接收完成: %1, 坏包 %2 → %3 ===")
                         .arg(summary)
                         .arg(stats.badPackets)
                         .arg(QFileInfo(m_filePath).fileName()));
    appendReceiveLog(transport::XmodemLogLevel::Monitor,
                     QStringLiteral("用外部工具和原始下发固件对比 (certutil -hashfile <file> SHA256)"));
}

/*
 * 每 20ms 推进状态机并刷新进度。参数：无。返回：无。
 */
void XmodePanel::onTick()
{
    if (!m_running)
    {
        return;
    }
    m_receiver->poll();
    /* 业务条件：poll 里可能已经收到 EOT/CAN 收尾，只刷新还在跑的那一轮。 */
    if (m_running)
    {
        refreshProgress();
    }
}

/*
 * 按状态机计数刷新状态行与进度条 (serial_page.py:2793-2813)。参数：无。返回：无。
 */
void XmodePanel::refreshProgress()
{
    const transport::XmodemStats stats = m_receiver->stats();
    const int total = m_receiver->totalPackets();
    /* 业务条件：握手报了固件大小时总包数已知，显示百分比并同步进度条。 */
    if (total > 0)
    {
        const int percent = qMin(100, stats.packets * 100 / total);
        setStatusText(QStringLiteral("接收中 %1/%2 包 (%3%) / %4 字节")
                          .arg(stats.packets)
                          .arg(total)
                          .arg(percent)
                          .arg(stats.bytes));
        if (m_progressBar->value() != percent)
        {
            m_progressBar->setValue(percent);
        }
        return;
    }
    setStatusText(QStringLiteral("接收中 %1 包 / %2 字节").arg(stats.packets).arg(stats.bytes));
}

/*
 * 收下一包就写进输出文件。参数：packetId 包序号，chunk 已按固件大小截断的数据。返回：无。
 */
void XmodePanel::onPacketStored(quint8 packetId, const QByteArray &chunk)
{
    Q_UNUSED(packetId);
    /* 业务条件：本轮文件没开着（已收尾/建文件失败）时不再写。 */
    if (m_fwFile == nullptr || !m_fwFile->isOpen())
    {
        return;
    }
    m_fwFile->write(chunk);
}

/*
 * 第二路串口读失败：记日志并取消这一轮。参数：reason 掉线原因。返回：无。
 */
void XmodePanel::onPortReadFailed(const QString &reason)
{
    appendReceiveLog(transport::XmodemLogLevel::Err,
                     QStringLiteral("!! 串口读失败: %1").arg(reason));
    /* 业务条件：还在接收就取消，由 finishReceiving 走中止收尾 (serial_page.py:4494-4499)。 */
    if (m_running)
    {
        m_receiver->cancel();
    }
}

/*
 * 关闭输出文件。参数：无。返回：无。
 */
void XmodePanel::closeOutputFile()
{
    if (m_fwFile != nullptr && m_fwFile->isOpen())
    {
        m_fwFile->close();
    }
}

/*
 * 六个故障开关复位，两个可恢复按钮的文字还原 (serial_page.py:4205-4211)。参数：无。返回：无。
 */
void XmodePanel::resetFaults()
{
    m_faults = transport::XmodemFaults();
    /* 业务条件：按钮还没建好（构造期）时只复位开关，不碰控件。 */
    if (m_faultButtons.size() == static_cast<int>(std::size(kFaultButtonSpecs)))
    {
        m_faultButtons.at(1)->setText(QStringLiteral("丢 ACK 至超时"));
        m_faultButtons.at(4)->setText(QStringLiteral("EOT 不 ACK"));
    }
    pushFaults();
}

/*
 * 启用/禁用六个故障按钮。参数：enabled 为假表示灰掉。返回：无。
 */
void XmodePanel::setFaultButtonsEnabled(bool enabled)
{
    for (QPushButton *button : m_faultButtons)
    {
        button->setEnabled(enabled);
    }
}

/*
 * 把界面这一侧的六个开关推给状态机。参数：无。返回：无。
 */
void XmodePanel::pushFaults()
{
    m_receiver->setFaults(m_faults);
}

/*
 * 故障注入：CAN 中止。参数：无。返回：无。
 */
void XmodePanel::onFaultCanAbort()
{
    m_faults.canAbort = true;
    pushFaults();
    appendReceiveLog(transport::XmodemLogLevel::Warn, QStringLiteral("已触发：发送双 CAN 并退出"));
}

/*
 * 故障注入：丢 ACK 至超时，再点一次恢复。参数：无。返回：无。
 */
void XmodePanel::onFaultDropAck()
{
    /* 业务条件：已经开着就再点一次恢复；否则置位并把按钮改成「恢复 ACK」(serial_page.py:4170-4178)。 */
    if (m_faults.dropAck)
    {
        m_faults.dropAck = false;
        m_faultButtons.at(1)->setText(QStringLiteral("丢 ACK 至超时"));
        pushFaults();
        appendReceiveLog(transport::XmodemLogLevel::Monitor, QStringLiteral("已恢复数据 ACK"));
        return;
    }
    m_faults.dropAck = true;
    m_faultButtons.at(1)->setText(QStringLiteral("恢复 ACK"));
    pushFaults();
    appendReceiveLog(transport::XmodemLogLevel::Warn, QStringLiteral("已触发：持续丢弃数据 ACK"));
}

/*
 * 故障注入：MCU 重启 / PID 干扰。参数：无。返回：无。
 */
void XmodePanel::onFaultPidReboot()
{
    m_faults.pidReboot = true;
    pushFaults();
    appendReceiveLog(transport::XmodemLogLevel::Warn, QStringLiteral("已触发：模拟 MCU 重启并发送 PID 干扰"));
}

/*
 * 故障注入：EOT 首次 NACK。参数：无。返回：无。
 */
void XmodePanel::onFaultEotNackOnce()
{
    /* 两个 EOT 故障互斥，置这个就清掉「EOT 不 ACK」并把它的按钮文字复位 (serial_page.py:4184-4188)。 */
    m_faults.eotNoAck = false;
    m_faults.eotNackOnce = true;
    m_faultButtons.at(4)->setText(QStringLiteral("EOT 不 ACK"));
    pushFaults();
    appendReceiveLog(transport::XmodemLogLevel::Warn, QStringLiteral("已触发：下一个 EOT 回复 NACK"));
}

/*
 * 故障注入：EOT 不 ACK，再点一次恢复。参数：无。返回：无。
 */
void XmodePanel::onFaultEotNoAck()
{
    /* 业务条件：已经开着就再点一次恢复；否则清掉一次性 NACK 并置持续丢 ACK (serial_page.py:4190-4199)。 */
    if (m_faults.eotNoAck)
    {
        m_faults.eotNoAck = false;
        m_faultButtons.at(4)->setText(QStringLiteral("EOT 不 ACK"));
        pushFaults();
        appendReceiveLog(transport::XmodemLogLevel::Monitor, QStringLiteral("已恢复 EOT ACK"));
        return;
    }
    m_faults.eotNackOnce = false;
    m_faults.eotNoAck = true;
    m_faultButtons.at(4)->setText(QStringLiteral("恢复 EOT ACK"));
    pushFaults();
    appendReceiveLog(transport::XmodemLogLevel::Warn, QStringLiteral("已触发：持续丢弃 EOT ACK"));
}

/*
 * 故障注入：下一包 NACK。参数：无。返回：无。
 */
void XmodePanel::onFaultNackNext()
{
    m_faults.nackNext = true;
    pushFaults();
    appendReceiveLog(transport::XmodemLogLevel::Warn, QStringLiteral("已触发：下一包回复 NACK"));
}

/*
 * 刷新打开按钮文字与端口状态标签。参数：open 是否已打开，port 端口名，baudRate 波特率。返回：无。
 */
void XmodePanel::updatePortControls(bool open, const QString &port, int baudRate)
{
    m_openButton->setText(open ? QStringLiteral("关闭串口") : QStringLiteral("打开串口"));
    /* 业务条件：未打开时状态标签回到「未打开」并用次要色 (serial_page.py:4266)。 */
    if (!open)
    {
        m_portStateLabel->setText(QStringLiteral("未打开"));
        m_portStateLabel->setStyleSheet(
            QStringLiteral("color:%1").arg(widgets::theme::getColor(QStringLiteral("muted"))));
        return;
    }
    m_portStateLabel->setText(QStringLiteral("已打开 %1 @ %2").arg(port).arg(baudRate));
    m_portStateLabel->setStyleSheet(
        QStringLiteral("color:%1").arg(widgets::theme::getColor(QStringLiteral("ok"))));
}

/*
 * 写状态行。参数：text 状态文本。返回：无。
 */
void XmodePanel::setStatusText(const QString &text)
{
    m_statusLabel->setText(text);
}

/*
 * 往接收日志追加一行。参数：level 颜色等级，text 消息原文。返回：无。
 */
void XmodePanel::appendReceiveLog(transport::XmodemLogLevel level, const QString &text)
{
    const QString line = QStringLiteral("[%1] %2")
                             .arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss")), text);
    m_logView->appendHtml(QStringLiteral("<span style=\"color:%1\">%2</span>")
                              .arg(logColor(level), line.toHtmlEscaped()));
    QScrollBar *bar = m_logView->verticalScrollBar();
    bar->setValue(bar->maximum());
}

/*
 * 把一段字节写到第二路串口。参数：bytes 待发字节。返回：无；写不了记「发送失败」。
 */
void XmodePanel::sendToPort(const QByteArray &bytes)
{
    /* 业务条件：串口没开（刚被关掉）时不再写，只记一条 (serial_page.py:4432-4442)。 */
    if (m_port == nullptr || !m_port->isOpen())
    {
        appendReceiveLog(transport::XmodemLogLevel::Err, QStringLiteral("!! 发送失败: 串口未打开"));
        return;
    }
    /* 业务条件：底层写失败（拔线）同样记一条。 */
    if (m_port->writeBytes(bytes) < 0)
    {
        appendReceiveLog(transport::XmodemLogLevel::Err, QStringLiteral("!! 发送失败: 写入串口失败"));
    }
}

/*
 * 从第二路串口取当前可读字节。参数：无。返回：取到的字节，没数据返回空。
 */
QByteArray XmodePanel::takeFromPort()
{
    if (m_port == nullptr)
    {
        return QByteArray();
    }
    const int available = m_port->bytesAvailable();
    /* 业务条件：没有可读字节就不调读接口，免得在真串口上白等一次读超时。 */
    if (available <= 0)
    {
        return QByteArray();
    }
    return m_port->readBytes(qMin(available, transport::kSerialMaxReadBytes));
}
}
