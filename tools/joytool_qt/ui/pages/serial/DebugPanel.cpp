#include "pages/serial/DebugPanel.h"

#include <QClipboard>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QMessageBox>
#include <QPushButton>
#include <QSplitter>
#include <QStatusBar>
#include <QTimer>
#include <QVBoxLayout>

#include "model/log_buffer.h"
#include "model/paths.h"
#include "pages/serial/CommandTablePanel.h"
#include "pages/serial/ConnectionBar.h"
#include "pages/serial/LogView.h"
#include "pages/serial/SendPanel.h"
#include "pages/serial/SerialBus.h"
#include "protocol/fmt.h"
#include "widgets/theme.h"

/*
 * 监视页：日志卡片 + 发送面板 + 命令表 + 设备卡片（连接条、工程目录、编译/烧录、日志文件）。
 * 数据流向（箭头向右表示调用/数据方向）：
 *   SerialBus::atFrameReceived ─► formatAtFrameLine ─► SerialBus::log ─► LogBuffer + 日志文件
 *   LogView 操作信号 ─► LogBuffer ─► LogView::rebuildFromBuffer
 *   工具按钮 ─► QProcess(powershell + idf.py) ─► 输出 ─► SerialBus::log
 * 基线：FB-001..FB-016、FB-283..FB-289。
 */
namespace pages
{
namespace
{
/* 日志刷新节拍 20ms，对齐 Python REFRESH_MS (serial_page.py:56)，在 16..33ms 区间内。 */
constexpr int kLogRefreshMs = 20;
/* 状态栏日志文件大小的刷新间隔，对齐源码 1 秒一次 (serial_page.py:3031-3034)。 */
constexpr int kStatusRefreshMs = 1000;
/* ESP-IDF 构建环境固定 dot-source 这一份配置 (serial_page.py:201 IDF_PROFILE)。 */
const char kIdfProfile[] = "C:\\Espressif\\tools\\Microsoft.v5.5.4.PowerShell_profile.ps1";
/* 日志文件框未记录时的占位文案 (serial_page.py:2215)。 */
QString noLogText()
{
    return QStringLiteral("未在记录日志 (连接串口后自动生成)");
}

/* 任务文案表，逐字对齐 Python TOOL_LABEL (serial_page.py:202)。 */
QString toolLabel(const QString &kind)
{
    if (kind == QStringLiteral("build"))
    {
        return QStringLiteral("编译");
    }
    if (kind == QStringLiteral("flash"))
    {
        return QStringLiteral("烧录");
    }
    return QStringLiteral("编译+烧录");
}

/* 大写字字节文本，对齐 Python 的 frame.hex(" ").upper() (serial_page.py:2781)。 */
QString hexBytes(const QByteArray &bytes)
{
    return QString::fromLatin1(bytes.toHex(' ')).toUpper();
}

/* 有主窗口状态栏就写一条提示：对齐 Python 的 app.set_status（单测没有主窗口时什么也不做）。 */
void showWindowStatus(QWidget *from, const QString &text)
{
    QMainWindow *mainWindow = qobject_cast<QMainWindow *>(from->window());
    /* 业务条件：控件已经被放进主窗口，才存在可以写的那条状态栏。 */
    if (mainWindow != nullptr && mainWindow->statusBar() != nullptr)
    {
        mainWindow->statusBar()->showMessage(text);
    }
}
}

/*
 * 构造监视页。参数：bus 串口总线，parent 父控件。返回：无。
 */
DebugPanel::DebugPanel(SerialBus *bus, QWidget *parent)
    : QWidget(parent)
    , m_bus(bus)
{
    setObjectName(QStringLiteral("debugPanel"));
    applyTheme();
    /* 卡片底色是内联 QSS，切配色后要按新 token 重设，否则浅色下仍是深色卡 (t17) */
    connect(widgets::theme::Theme::instance(), &widgets::theme::Theme::changed, this,
            [this]() { applyTheme(); });

    m_table = new CommandTable;
    const QString tablePath = QDir(paths::appDir()).filePath(QStringLiteral("commands.json"));
    QString error;
    /* 首次运行先播种再读：模板取自打包资源 :/commands.json，生成的副本落在程序目录，
       对齐 Python 的 _seed_default_commands + _load_commands (serial_page.py:3178-3207)。 */
    m_table->seedFromTemplate(paths::resourcePath(QStringLiteral("commands.json")), tablePath, &error);
    /* 从 Qt 资源复制出来的文件会带着只读权限，保存就必然失败；播种后补回可写（文件不存在时这步无害）。 */
    QFile::setPermissions(tablePath, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser
                                       | QFile::WriteUser | QFile::ReadGroup | QFile::ReadOther);
    m_table->load(tablePath, &error);
    rebuildRspSpecs();

    m_tool = new QProcess(this);
    /* 输出只走一条通道：stdout 与 stderr 合并成日志行 (serial_page.py:3147)。 */
    m_tool->setProcessChannelMode(QProcess::MergedChannels);
#ifdef Q_OS_WIN
    /* CREATE_NO_WINDOW：不弹黑色控制台窗口 (serial_page.py:3144)。 */
    m_tool->setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *args)
    {
        args->flags |= 0x08000000;
    });
#endif
    connect(m_tool, &QProcess::readyReadStandardOutput, this, &DebugPanel::appendToolChunk);
    connect(m_tool, &QProcess::finished, this, &DebugPanel::onToolFinished);

    QVBoxLayout *layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 12, 16, 16);
    layout->setSpacing(10);

    m_sendArea = buildSendArea();
    QSplitter *split = new QSplitter(Qt::Horizontal, this);
    split->setObjectName(QStringLiteral("logSplitter"));
    split->addWidget(buildLogCard());
    split->addWidget(m_sendArea);
    split->setStretchFactor(0, 1);
    split->setStretchFactor(1, 0);
    m_sendArea->hide();   /* 默认只显示日志，发送面板从日志标题栏展开 (serial_page.py:2147-2149) */
    layout->addWidget(split, 1);
    layout->addWidget(buildDeviceCards());

    wireLogView();
    wireBus();

    m_refreshTimer = new QTimer(this);
    m_refreshTimer->setInterval(kLogRefreshMs);
    connect(m_refreshTimer, &QTimer::timeout, m_logView, &LogView::refreshFromBuffer);
    m_refreshTimer->start();

    /* 四段状态栏常显；第一段与第三段由本页供数，二、四段由日志视图自己算 (FB-050)。 */
    m_logView->setStatusBarVisible(true);
    refreshConnectionStatus();
    refreshLogFileInfo();
    /* 日志文件大小按源码 1 秒节流刷新（serial_page.py:3031-3034），不必每行都 stat 磁盘。 */
    QTimer *fileSizeTimer = new QTimer(this);
    fileSizeTimer->setInterval(kStatusRefreshMs);
    connect(fileSizeTimer, &QTimer::timeout, this, &DebugPanel::refreshLogFileInfo);
    fileSizeTimer->start();
}

/*
 * 析构监视页。参数：无。返回：无；先收掉还在跑的编译/烧录子进程。
 */
DebugPanel::~DebugPanel()
{
    /* 业务条件：子进程还在跑就先杀掉并等它退出，免得多活过窗口。 */
    if (m_tool != nullptr && m_tool->state() != QProcess::NotRunning)
    {
        m_tool->kill();
        m_tool->waitForFinished(1000);
    }
}

/*
 * 造设备卡片。参数：无。返回：连接条 + 工程目录/工具按钮 + 日志文件行的卡片。
 */
QWidget *DebugPanel::buildDeviceCards()
{
    QFrame *card = new QFrame(this);
    card->setObjectName(QStringLiteral("deviceCard"));
    QVBoxLayout *layout = new QVBoxLayout(card);
    layout->setContentsMargins(12, 10, 12, 10);
    layout->setSpacing(8);

    m_bar = new ConnectionBar(m_bus, card);
    layout->addWidget(m_bar);

    QHBoxLayout *toolRow = new QHBoxLayout;
    QLabel *rootCaption = new QLabel(QStringLiteral("工程目录"), card);
    rootCaption->setObjectName(QStringLiteral("deviceCaption"));
    toolRow->addWidget(rootCaption);
    m_projectRootEdit = new QLineEdit(card);
    m_projectRootEdit->setObjectName(QStringLiteral("projectRootEdit"));
    m_projectRootEdit->setPlaceholderText(QStringLiteral("留空使用默认工程目录"));
    m_projectRootEdit->setToolTip(QStringLiteral("留空使用默认工程目录"));
    toolRow->addWidget(m_projectRootEdit, 1);
    QPushButton *chooseButton = new QPushButton(QStringLiteral("选择目录"), card);
    chooseButton->setObjectName(QStringLiteral("chooseProjectRootButton"));
    connect(chooseButton, &QPushButton::clicked, this, &DebugPanel::chooseProjectRoot);
    toolRow->addWidget(chooseButton);
    toolRow->addSpacing(8);
    /* 三个工具按钮自左向右是「编译 / 烧录 / 编译+烧录」(serial_page.py:2190-2198)。 */
    m_buildButton = new QPushButton(QStringLiteral("编译"), card);
    m_buildButton->setObjectName(QStringLiteral("buildButton"));
    m_flashButton = new QPushButton(QStringLiteral("烧录"), card);
    m_flashButton->setObjectName(QStringLiteral("flashButton"));
    m_buildFlashButton = new QPushButton(QStringLiteral("编译+烧录"), card);
    m_buildFlashButton->setObjectName(QStringLiteral("buildFlashButton"));
    toolRow->addWidget(m_buildButton);
    toolRow->addWidget(m_flashButton);
    toolRow->addWidget(m_buildFlashButton);
    layout->addLayout(toolRow);

    QHBoxLayout *logRow = new QHBoxLayout;
    QLabel *logCaption = new QLabel(QStringLiteral("日志文件"), card);
    logCaption->setObjectName(QStringLiteral("deviceCaption"));
    logRow->addWidget(logCaption);
    m_logFileEdit = new QLineEdit(card);
    m_logFileEdit->setObjectName(QStringLiteral("logFileEdit"));
    m_logFileEdit->setReadOnly(true);
    m_logFileEdit->setText(noLogText());
    logRow->addWidget(m_logFileEdit, 1);
    QPushButton *copyButton = new QPushButton(QStringLiteral("复制"), card);
    copyButton->setObjectName(QStringLiteral("copyLogPathButton"));
    connect(copyButton, &QPushButton::clicked, this, &DebugPanel::copyLogPath);
    logRow->addWidget(copyButton);
    layout->addLayout(logRow);

    connect(m_buildButton, &QPushButton::clicked, this, [this]()
    {
        startTool(QStringLiteral("build"));
    });
    connect(m_flashButton, &QPushButton::clicked, this, [this]()
    {
        startTool(QStringLiteral("flash"));
    });
    connect(m_buildFlashButton, &QPushButton::clicked, this, [this]()
    {
        startTool(QStringLiteral("buildflash"));
    });
    return card;
}

/*
 * 造日志卡片。参数：无。返回：标题行 + 内嵌日志视图的卡片。
 */
QWidget *DebugPanel::buildLogCard()
{
    QFrame *card = new QFrame(this);
    card->setObjectName(QStringLiteral("logCard"));
    QVBoxLayout *layout = new QVBoxLayout(card);
    layout->setContentsMargins(12, 8, 12, 10);
    layout->setSpacing(6);

    QHBoxLayout *header = new QHBoxLayout;
    header->addStretch(1);
    m_sendToggleButton = new QPushButton(QStringLiteral("显示发送面板"), card);
    m_sendToggleButton->setObjectName(QStringLiteral("sendPanelToggleButton"));
    connect(m_sendToggleButton, &QPushButton::clicked, this, [this]()
    {
        setSendPanelVisible(m_sendArea->isHidden());
    });
    header->addWidget(m_sendToggleButton);
    layout->addLayout(header);

    m_logView = new LogView(m_bus->logBuffer(), card);
    m_logView->setObjectName(QStringLiteral("debugLogView"));
    layout->addWidget(m_logView, 1);
    return card;
}

/*
 * 造发送区。参数：无。返回：发送面板与命令表上下排列的容器。
 */
QWidget *DebugPanel::buildSendArea()
{
    QWidget *area = new QWidget(this);
    area->setObjectName(QStringLiteral("sendArea"));
    QVBoxLayout *layout = new QVBoxLayout(area);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    m_sendPanel = new SendPanel(m_bus, m_table, area);
    m_sendPanel->setObjectName(QStringLiteral("sendPanel"));
    m_commandPanel = new CommandTablePanel(m_bus, m_table, area);
    m_commandPanel->setObjectName(QStringLiteral("commandTablePanel"));
    /* 命令表一改（编辑/增删/导入/保存）就重建回包映射，DEV-RX 行立刻用新名称与新的解码类型。 */
    connect(m_commandPanel, &CommandTablePanel::tableChanged, this, &DebugPanel::rebuildRspSpecs);
    layout->addWidget(m_sendPanel);
    layout->addWidget(m_commandPanel, 1);
    /* 发送栏最小宽度：再窄右侧按钮会被挤到窗口外 (serial_page.py:2141)。 */
    area->setMinimumWidth(520);
    return area;
}

/*
 * 发送面板。参数：无。返回：发送面板指针，活得比本页短（供 SerialPage 接标签栏按钮）。
 */
SendPanel *DebugPanel::sendPanel() const
{
    return m_sendPanel;
}

/* 发送面板是否展开。参数：无。返回：真为展开；窗口还没显示到屏幕上也算展开。 */
bool DebugPanel::isSendPanelVisible() const
{
    return m_sendArea != nullptr && !m_sendArea->isHidden();
}

/*
 * 展开或收起发送面板。
 * 参数：visible 目标状态。返回：真为已切到目标状态，假为循环发送中拒绝收起。
 */
bool DebugPanel::setSendPanelVisible(bool visible)
{
    /* 业务条件：已经是目标状态就直接成功返回，重复调用不再改控件 (serial_page.py:2382-2384)。 */
    if (visible == isSendPanelVisible())
    {
        return true;
    }
    /* 业务条件：循环发送进行中不许收起，否则「停止循环」按钮会连面板一起消失；
       只在监视区提示，主窗口状态栏与展开按钮上都不显示 (serial_page.py:2385-2387)。 */
    if (!visible && m_sendPanel->isLoopRunning())
    {
        m_bus->log(joytool::LogLevel::Monitor, QStringLiteral("!! 循环发送中，请先停止循环"));
        return false;
    }
    m_sendArea->setVisible(visible);
    m_sendToggleButton->setText(visible ? QStringLiteral("隐藏发送面板") : QStringLiteral("显示发送面板"));
    /* 业务条件：刚展开时通知外层判断导航栏是否放得下 (FB-480)。 */
    if (visible)
    {
        emit sendPanelShown();
    }
    return true;
}

/*
 * 重建回包映射。参数：无。返回：无。
 */
void DebugPanel::rebuildRspSpecs()
{
    m_rspSpecs.clear();
    for (const RspSpec &spec : m_table->buildRspSpec())
    {
        m_rspSpecs.insert(spec.aid, spec);
    }
}

/*
 * 把日志视图的操作信号落到日志缓冲。参数：无。返回：无。
 */
void DebugPanel::wireLogView()
{
    joytool::LogBuffer *buffer = m_bus->logBuffer();
    connect(m_logView, &LogView::levelFilterChanged, this, [this, buffer](joytool::LogLevelFilter filter)
    {
        buffer->setLevelFilter(filter);
        m_logView->rebuildFromBuffer();
        updateMatchLabel();
    });
    connect(m_logView, &LogView::searchChanged, this, [this, buffer](const QString &term, bool onlyMatch)
    {
        buffer->setSearch(term, onlyMatch);
        m_logView->rebuildFromBuffer();
        updateMatchLabel();
    });
    connect(m_logView, &LogView::searchStepRequested, this, [this, buffer](int direction)
    {
        buffer->searchNext(direction);
        m_logView->rebuildFromBuffer();
        updateMatchLabel();
    });
    connect(m_logView, &LogView::pauseToggled, this, [buffer](bool paused)
    {
        buffer->setPaused(paused);
    });
    connect(m_logView, &LogView::autoScrollToggled, this, [buffer](bool on)
    {
        buffer->setAutoScroll(on);
    });
    connect(m_logView, &LogView::scrollAwayChanged, this, [buffer](bool away)
    {
        /* 用户手动滚离底部就暂停自动跟随，滚回底部再贴回最新行 (serial_page.py:571)。 */
        buffer->setAutoScroll(!away);
        if (!away)
        {
            buffer->jumpToBottom();
        }
    });
    connect(m_logView, &LogView::clearRequested, this, [this, buffer]()
    {
        buffer->clear();
        m_logView->rebuildFromBuffer();
        updateMatchLabel();
    });
    connect(m_logView, &LogView::saveRequested, this, &DebugPanel::saveLog);
    connect(m_logView, &LogView::openFileRequested, this, &DebugPanel::openLogFiles);
    connect(m_logView, &LogView::copyPathRequested, this, &DebugPanel::copyLogPath);
    connect(m_bus, &SerialBus::droppedCountChanged, m_logView, &LogView::setDroppedCount);
    updateMatchLabel();
}

/*
 * 把总线信号接到界面。参数：无。返回：无。
 */
void DebugPanel::wireBus()
{
    connect(m_bus, &SerialBus::atFrameReceived, this, [this](const protocol::AtFrame &frame)
    {
        m_bus->log(joytool::LogLevel::Monitor, formatAtFrameLine(frame));
    });
    connect(m_bus, &SerialBus::logFileChanged, this, [this](const QString &path)
    {
        refreshLogFileField(path);
        refreshLogFileInfo();
    });
    /* 四段状态栏第一段跟着串口状态走：已连接 / 等待重连 / 未连接 (serial_page.py:3022-3027)。 */
    connect(m_bus, &SerialBus::stateChanged, this, [this](transport::SerialState)
    {
        refreshConnectionStatus();
    });
    connect(m_bus, &SerialBus::connected, this, [this](const QString &, int)
    {
        refreshConnectionStatus();
    });
    connect(m_bus, &SerialBus::disconnected, this, [this]()
    {
        refreshConnectionStatus();
    });
    connect(m_bus, &SerialBus::waitingForPort, this, [this](const QString &)
    {
        refreshConnectionStatus();
    });
}

/*
 * 刷新状态栏第一段。参数：无。返回：无。
 */
void DebugPanel::refreshConnectionStatus()
{
    /* 业务条件：没在监视 —— 未连接 (serial_page.py:3022-3023)。 */
    if (!m_bus->isMonitoring())
    {
        m_logView->setConnectionStatus(false, QStringLiteral("未连接"));
        return;
    }
    /* 业务条件：端口真的开着 —— 显示端口与波特率 (serial_page.py:3024-3025)。 */
    if (m_bus->isOpen())
    {
        m_logView->setConnectionStatus(
            true, QStringLiteral("● 已连接 %1@%2").arg(m_bus->portName()).arg(m_bus->baudRate()));
        return;
    }
    /* 其余情况：已启动监视但端口没开，正在等设备回来 (serial_page.py:3026-3027)。 */
    m_logView->setConnectionStatus(false,
                                   QStringLiteral("◐ 等待 %1 重连…").arg(m_bus->portName()));
}

/*
 * 刷新状态栏第三段。参数：无。返回：无。
 */
void DebugPanel::refreshLogFileInfo()
{
    const QString path = m_bus->logFilePath();
    /* 业务条件：没在记录日志 —— 这一段由日志视图自己隐藏 (serial_page.py:3029-3030)。 */
    if (path.isEmpty())
    {
        m_logView->setLogFileInfo(QString(), 0);
        return;
    }
    m_logView->setLogFileInfo(path, QFileInfo(path).size());
}

/*
 * 格式化一帧 AT 回包。参数：frame 整帧回包。返回：DEV-RX 日志行。
 */
QString DebugPanel::formatAtFrameLine(const protocol::AtFrame &frame) const
{
    const RspSpec spec = m_rspSpecs.value(frame.commandId);
    /* 命令字按 Python 的 f"0x{aid:04X}" 大写四位；命令表里没登记这个回包就只显示命令字。 */
    QString head = QStringLiteral("0x")
        + QString::number(frame.commandId, 16).toUpper().rightJustified(4, QLatin1Char('0'));
    if (!spec.name.isEmpty())
    {
        head += QStringLiteral(" ") + spec.name;
    }
    QString line = QStringLiteral("DEV-RX> %1  | %2 len=%3")
                       .arg(hexBytes(frame.raw), head)
                       .arg(frame.payload.size());
    /* 业务条件：空负载只报长度不解码 (serial_page.py:2782-2783)。 */
    if (!frame.payload.isEmpty())
    {
        line += QStringLiteral(" = ")
            + protocol::formatPayload(frame.payload, protocol::fmtKindFromName(spec.fmt));
    }
    return line;
}

/*
 * 刷新命中标签。参数：无。返回：无。
 */
void DebugPanel::updateMatchLabel()
{
    joytool::LogBuffer *buffer = m_bus->logBuffer();
    m_logView->setMatchLabel(buffer->matchPosition(), buffer->matchCount());
}

/*
 * 换配色后重设设备卡与日志卡的内联 QSS，卡片底色跟当前配色 (t17)。
 * 参数：无。返回：无。
 */
void DebugPanel::applyTheme()
{
    setStyleSheet(QStringLiteral("QFrame#deviceCard, QFrame#logCard {"
                                 " background-color: %1; border-radius: 8px; }")
                      .arg(widgets::theme::getColor(QStringLiteral("card"))));
}

/*
 * 刷新日志文件框。参数：path 新路径，空表示没在记录。返回：无。
 */
void DebugPanel::refreshLogFileField(const QString &path)
{
    m_logFileEdit->setText(path.isEmpty() ? noLogText() : path);
}

/*
 * 复制日志路径。参数：无。返回：无；未记录时只在状态栏提示 (serial_page.py:3001-3009)。
 */
void DebugPanel::copyLogPath()
{
    const QString path = m_bus->logFilePath();
    /* 业务条件：还没开始记录日志，剪贴板保持不动，只提示一句。 */
    if (path.isEmpty())
    {
        showWindowStatus(this, QStringLiteral("!! 当前未在记录日志"));
        return;
    }
    QGuiApplication::clipboard()->setText(path);
    showWindowStatus(this, QStringLiteral("已复制日志路径: %1").arg(path));
}

/*
 * 打开日志文件离线回放。参数：无。返回：无。
 */
void DebugPanel::openLogFiles()
{
    const QStringList files = QFileDialog::getOpenFileNames(
        this, QStringLiteral("选择日志文件 (可多选, 可重复加载)"), paths::appDir(),
        QStringLiteral("日志 (*.log);;文本 (*.txt);;所有文件 (*.*)"));
    for (const QString &path : files)
    {
        QFile handle(path);
        /* 业务条件：文件打不开就提示并继续读下一个 (serial_page.py:2994-2996)。 */
        if (!handle.open(QIODevice::ReadOnly | QIODevice::Text))
        {
            m_bus->log(joytool::LogLevel::Monitor,
                       QStringLiteral("!! 打开日志失败 %1: %2").arg(path, handle.errorString()));
            continue;
        }
        QStringList lines = QString::fromUtf8(handle.readAll()).split(QLatin1Char('\n'));
        /* 业务条件：文件以换行结尾会多切出一个空段，按 Python splitlines 的口径去掉它。 */
        if (!lines.isEmpty() && lines.last().isEmpty())
        {
            lines.removeLast();
        }
        QList<joytool::LogLine> batch;
        for (const QString &raw : lines)
        {
            QString text = raw;
            while (text.endsWith(QLatin1Char('\r')))
            {
                text.chop(1);
            }
            batch.append(joytool::LogLine{joytool::parseLogLevel(text), text});
        }
        m_bus->logBuffer()->appendBatch(batch);
        m_bus->log(joytool::LogLevel::Monitor,
                   QStringLiteral("▤ 已读取 %1 (%2 行)").arg(QFileInfo(path).fileName()).arg(batch.size()));
    }
}

/*
 * 保存日志缓冲到文件。参数：无。返回：无。
 */
void DebugPanel::saveLog()
{
    joytool::LogBuffer *buffer = m_bus->logBuffer();
    const QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("保存日志"),
        QDir(paths::appDir()).filePath(QStringLiteral("serial-log.txt")),
        QStringLiteral("文本 (*.txt);;日志 (*.log);;所有文件 (*.*)"));
    if (path.isEmpty())
    {
        return;
    }
    QFile handle(path);
    /* 业务条件：目标文件写不开就提示，不动内存里的日志。 */
    if (!handle.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        m_bus->log(joytool::LogLevel::Monitor,
                   QStringLiteral("!! 保存日志失败 %1: %2").arg(path, handle.errorString()));
        return;
    }
    QByteArray text;
    for (int index = 0; index < buffer->totalCount(); ++index)
    {
        text += buffer->lineAt(index).text.toUtf8();
        text += '\n';
    }
    handle.write(text);
    m_bus->log(joytool::LogLevel::Monitor,
               QStringLiteral("▤ 已保存 %1 (%2 行)").arg(path).arg(buffer->totalCount()));
}

/*
 * 选工程目录。参数：无。返回：无；取消时保持原值 (serial_page.py:3087-3091)。
 */
void DebugPanel::chooseProjectRoot()
{
    const QString path = QFileDialog::getExistingDirectory(
        this, QStringLiteral("选择 ESP-IDF 工程目录"), toolProjectRoot());
    if (path.isEmpty())
    {
        return;
    }
    m_projectRootEdit->setText(QDir::toNativeSeparators(path));
}

/*
 * 启动编译/烧录任务。参数：kind 取 build/flash/buildflash。返回：无。
 */
void DebugPanel::startTool(const QString &kind)
{
    /* 业务条件：已有编译/烧录任务在跑就不许起第二个 (serial_page.py:3100-3102)。 */
    if (m_portActivity.testFlag(PortActivityFlag::Tool))
    {
        m_bus->log(joytool::LogLevel::Monitor, QStringLiteral("!! 已有编译/烧录任务在运行, 请稍候"));
        return;
    }
    /* 业务条件：US673 升级占着串口，不许起编译/烧录 (serial_page.py:3103-3105)。 */
    if (m_portActivity.testFlag(PortActivityFlag::Upgrade))
    {
        m_bus->log(joytool::LogLevel::Monitor, QStringLiteral("!! US673 串口烧录进行中, 请稍候"));
        return;
    }
    /* 业务条件：产测流程占着串口，不许起编译/烧录 (serial_page.py:3106-3108)。 */
    if (m_portActivity.testFlag(PortActivityFlag::Factory))
    {
        m_bus->log(joytool::LogLevel::Monitor, QStringLiteral("!! 产测进行中, 请稍候"));
        return;
    }
    const QString root = toolProjectRoot();
    /* 业务条件：目录里没有 CMakeLists.txt 就不是 ESP-IDF 工程根，拒绝执行 (serial_page.py:3110-3113)。 */
    if (!QFileInfo::exists(QDir(root).filePath(QStringLiteral("CMakeLists.txt"))))
    {
        m_bus->log(joytool::LogLevel::Monitor, QStringLiteral("!! 不是 ESP-IDF 工程目录: %1").arg(root));
        QMessageBox::warning(this, QStringLiteral("工程目录"),
                             QStringLiteral("所选目录中没有 CMakeLists.txt，请重新选择工程根目录。"));
        return;
    }
    const bool needPort = (kind != QStringLiteral("build"));
    QString port = m_bar->selectedPort();
    /* 业务条件：烧录类任务先用下拉框的端口，空了再自动探测 ESP32 口 (serial_page.py:3114-3115)。 */
    if (needPort && port.isEmpty())
    {
        port = detectEsp32Port();
    }
    /* 业务条件：探测也没有端口就拒绝执行，不能瞎烧 (serial_page.py:3116-3118)。 */
    if (needPort && port.isEmpty())
    {
        m_bus->log(joytool::LogLevel::Monitor, QStringLiteral("!! 未选择/检测到端口, 无法烧录"));
        return;
    }
    launchTool(kind, port, root);
}

/*
 * 取任务用的工程根。参数：无。返回：输入框解析后的绝对路径，留空则是默认工程根。
 */
QString DebugPanel::toolProjectRoot() const
{
    return paths::projectRootFromInput(m_projectRootEdit->text(), m_bus->projectRoot());
}

/*
 * 组构建命令。参数：kind 任务类型，port 烧录端口。返回：整条 PowerShell 命令。
 */
QString DebugPanel::toolCommand(const QString &kind, const QString &port) const
{
    const QString prefix = QStringLiteral(". '%1'; ").arg(QString::fromLatin1(kIdfProfile));
    if (kind == QStringLiteral("build"))
    {
        return prefix + QStringLiteral("idf.py build");
    }
    if (kind == QStringLiteral("flash"))
    {
        return prefix + QStringLiteral("idf.py -p %1 flash").arg(port);
    }
    return prefix + QStringLiteral("idf.py -p %1 build flash").arg(port);
}

/*
 * 起子进程。参数：kind 任务类型，port 端口，root 工程根。返回：无。
 */
void DebugPanel::launchTool(const QString &kind, const QString &port, const QString &root)
{
    m_toolRunning = true;
    m_toolKind = kind;
    m_toolPending.clear();
    m_toolReconnect = false;
    /* 先告诉宿主「编译/烧录开始了」：按钮置灰与连接按钮禁用都由 SerialPage 汇总后推回来。 */
    emit toolRunningChanged(true);
    const bool needPort = (kind != QStringLiteral("build"));
    /* 业务条件：监视器正占着串口，烧录前先断开让给 esptool，结束时自动重连 (serial_page.py:3123-3127)。 */
    if (needPort && m_bus->isMonitoring())
    {
        m_bus->log(joytool::LogLevel::Monitor, QStringLiteral("=== 烧录前断开串口, 释放端口给 esptool ==="));
        m_bar->disconnectMonitor();
        m_toolReconnect = true;
    }
    m_bus->log(joytool::LogLevel::Monitor,
               QStringLiteral("=== 开始%1  (cwd=%2) ===").arg(toolLabel(kind), root));
    m_tool->setWorkingDirectory(root);
    const QStringList arguments = {QStringLiteral("-NoProfile"), QStringLiteral("-ExecutionPolicy"),
                                   QStringLiteral("Bypass"), QStringLiteral("-Command"),
                                   toolCommand(kind, port)};
    m_tool->start(QStringLiteral("powershell"), arguments);
}

/*
 * 把子进程输出里凑成整行的部分写进日志。参数：无。返回：无。
 */
void DebugPanel::appendToolChunk()
{
    const QString chunk = m_toolPending + QString::fromUtf8(m_tool->readAllStandardOutput());
    const QStringList lines = chunk.split(QLatin1Char('\n'));
    /* 末段可能还没收到换行：留到下次拼接，别把一行输出拆成两条日志。 */
    m_toolPending = lines.last();
    for (int index = 0; index + 1 < lines.size(); ++index)
    {
        QString line = lines.at(index);
        while (line.endsWith(QLatin1Char('\r')))
        {
            line.chop(1);
        }
        m_bus->log(joytool::LogLevel::Monitor, line);
    }
}

/*
 * 子进程结束收尾。参数：exitCode 退出码，status 退出方式。返回：无。
 */
void DebugPanel::onToolFinished(int exitCode, QProcess::ExitStatus status)
{
    appendToolChunk();
    /* 业务条件：最后一行输出没有换行结尾，收尾时补写一次，别把它丢掉。 */
    if (!m_toolPending.isEmpty())
    {
        m_bus->log(joytool::LogLevel::Monitor, m_toolPending);
        m_toolPending.clear();
    }
    const bool ok = (status == QProcess::NormalExit && exitCode == 0);
    const QString result = ok ? QStringLiteral("成功") : QStringLiteral("失败");
    m_bus->log(joytool::LogLevel::Monitor,
               QStringLiteral("=== %1%2 (退出码 %3) ===").arg(toolLabel(m_toolKind), result).arg(exitCode));
    m_toolRunning = false;
    /* 先告诉宿主任务结束：按钮恢复由 SerialPage 汇总后推回来，避免两处各改一遍。 */
    emit toolRunningChanged(false);
    /* 业务条件：这次烧录前是工具主动断开的，任务结束后把监视接回去 (serial_page.py:3162-3165)。 */
    if (m_toolReconnect)
    {
        m_toolReconnect = false;
        m_bus->log(joytool::LogLevel::Monitor, QStringLiteral("=== 烧录结束, 重新连接串口 ==="));
        m_bar->connectMonitor();
    }
}

/*
 * 收下活动状态。参数：activity 当前占用状态。返回：无。
 */
void DebugPanel::setPortActivity(PortActivityFlags activity)
{
    m_portActivity = activity;
    /* 发送侧（自由发送、循环、命令表「发送本行」）读的就是这一份，必须与宿主保持同一口径。 */
    pages::setPortActivity(activity);
    applyActivityToWidgets();
}

/*
 * 按活动状态刷新控件。参数：无。返回：无。
 */
void DebugPanel::applyActivityToWidgets()
{
    /* 业务条件：自己正在编译/烧录，或 US673 升级占着串口 —— 两种都按源码置灰工具按钮；
       产测/录音期间按钮保持可点，点了由 startTool 逐条提示 (serial_page.py:3100-3108、3656-3657)。 */
    const bool toolEnabled = !(m_portActivity.testFlag(PortActivityFlag::Tool)
                               || m_portActivity.testFlag(PortActivityFlag::Upgrade));
    setToolButtonsEnabled(toolEnabled);
    /* 业务条件：编译/烧录或 US673 升级期间串口归它们用，连接/断开按钮置灰 (serial_page.py:3127、3656-3657)。 */
    m_bar->setConnectEnabled(!(m_portActivity.testFlag(PortActivityFlag::Tool)
                               || m_portActivity.testFlag(PortActivityFlag::Upgrade)));
}

/*
 * 置灰/恢复工具按钮。参数：enabled 为假表示任务进行中。返回：无。
 */
void DebugPanel::setToolButtonsEnabled(bool enabled)
{
    m_buildButton->setEnabled(enabled);
    m_flashButton->setEnabled(enabled);
    m_buildFlashButton->setEnabled(enabled);
}
}
