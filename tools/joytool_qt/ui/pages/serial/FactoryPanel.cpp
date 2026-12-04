#include "pages/serial/FactoryPanel.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFontMetrics>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QSplitter>
#include <QTimer>
#include <QVBoxLayout>

#include "model/log_buffer.h"
#include "model/paths.h"
#include "model/settings.h"
#include "pages/serial/SendPanel.h"
#include "pages/serial/SerialBus.h"
#include "widgets/controls.h"
#include "widgets/theme.h"

/*
 * 产测页（对外行为见 FactoryPanel.h）：参数卡、判定结果、产测日志与启动校验。
 * 第二翻译单元 FactoryPanelSequencer.cpp 放五步序列与运行结果落地；两处共用 FactoryEvent/FactoryRun。
 * 数据流向（箭头向右表示调用/数据方向）：
 *   启动按钮 ─► toggleFactory ─[校验/存配置]─► spawnWorker ─► 五步序列（子线程，见另一 TU）
 *   信箱 ─► drainEvents(50ms) ─► 步骤行 / 徽章 / 日志 / 人工按钮（落地也在另一 TU）
 *   恢复出厂按钮 ─► notice(Question) ─► writeAt(0x0203) ─► 串口
 * 函数目录（按定义顺序）：
 *   makeCaption / wakeManual / paintRole                                纯工具
 *   FactoryPanel 的造卡片、校验、配置读写、恢复出厂、停机                界面
 * 基线：FB-204..FB-253。
 */
namespace pages
{
namespace
{
/* 产测命令字与界面阈值，逐字对齐 serial_page.py:229-252；数字具名，避免散落在流程里。 */
constexpr quint16 kAidFactoryReset = 0x0203;
constexpr int kSsidMaxBytes = 31;         /* WiFi 名 UTF-8 字节上限 */
constexpr int kPwdMaxBytes = 63;          /* WiFi 密码 UTF-8 字节上限 */
constexpr int kDrainMs = 50;              /* 信箱轮询节拍 */
constexpr int kStopWaitMs = 6000;         /* 停机时等 worker 退出的上限 */
constexpr int kProcessSliceMs = 20;       /* 停机转事件循环的单片时长 */
constexpr int kHintWrapPx = 420;          /* 人工提示的换行宽 (serial_page.py:4815) */
constexpr int kEntryChars = 22;           /* 两个输入框宽 (serial_page.py:4779、4783) */

/* 判定结果五行的键与文案，逐字对齐 serial_page.py:4836-4838。 */
struct StepDef
{
    const char *key;   /* 步骤键，事件与颜色表都用它 */
    const char *name;  /* 行文案（含圈号） */
};

constexpr StepDef kStepDefs[] =
{
    {"version",   "① 固件版本"},
    {"enter",     "② 进入产测"},
    {"wifi_send", "③ 下发 WiFi"},
    {"wifi_conn", "④ WiFi 连接"},
    {"loop",      "⑤ 回环 (MIC+SPK)"},
};
constexpr int kStepCount = static_cast<int>(sizeof(kStepDefs) / sizeof(kStepDefs[0]));

/* 造一个字段名标签：小字号，对齐 Python _mk_caption。参数：text 文案，parent 父控件。返回：标签。 */
QLabel *makeCaption(const QString &text, QWidget *parent)
{
    QLabel *label = new QLabel(text, parent);
    label->setObjectName(QStringLiteral("factoryCaption"));
    label->setFont(widgets::theme::uiFont(widgets::theme::FS_SM));
    return label;
}

/* 叫醒还在等人工确认的 worker，别让它对着已取消的一轮等满 120 秒。参数：run 本轮状态。返回：无。 */
void wakeManual(FactoryRun &run)
{
    run.manualCv.notify_all();
}
}

/*
 * 按语义角色给标签上色；role 是 theme 的 token（ok/warn/danger/faint/muted）。
 * 参数：label 目标标签，role 语义角色。返回：无。
 */
void FactoryPanel::paintRole(QLabel *label, const QString &role)
{
    if (label == nullptr)
    {
        return;
    }
    label->setStyleSheet(QStringLiteral("color: %1;").arg(widgets::theme::getColor(role)));
}
/*
 * 构造产测页。参数：bus 串口总线，parent 父控件。返回：无。
 */
FactoryPanel::FactoryPanel(SerialBus *bus, QWidget *parent)
    : QWidget(parent)
    , m_bus(bus)
{
    setObjectName(QStringLiteral("factoryPanel"));
    m_configFile = QDir(paths::appDir()).filePath(QStringLiteral("factory_config.json"));

    QVBoxLayout *layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 12, 16, 16);
    layout->setSpacing(10);
    layout->addWidget(buildBody(), 1);

    connect(m_startButton, &QPushButton::clicked, this, &FactoryPanel::toggleFactory);
    connect(m_okButton, &QPushButton::clicked, this, [this]() { answerManual(true); });
    connect(m_ngButton, &QPushButton::clicked, this, [this]() { answerManual(false); });
    connect(m_resetButton, &QPushButton::clicked, this, &FactoryPanel::resetFactory);
    /* 断开串口时中止产测，否则各步要耗完自己的超时才退出 (serial_page.py:2541-2542)。 */
    connect(m_bus, &SerialBus::disconnected, this, &FactoryPanel::abortRunningTest);
    connect(widgets::theme::Theme::instance(), &widgets::theme::Theme::changed,
            this, &FactoryPanel::refreshColors);
    /* 退出程序时先停产测：SerialPage 析构时串口总线先于本页销毁，worker 不能活到那之后。 */
    connect(qApp, &QCoreApplication::aboutToQuit, this, &FactoryPanel::stopAndJoin);

    loadConfig();
    m_drainTimer = new QTimer(this);
    m_drainTimer->setInterval(kDrainMs);
    connect(m_drainTimer, &QTimer::timeout, this, &FactoryPanel::drainEvents);
    m_drainTimer->start();
}

/*
 * 析构产测页。参数：无。返回：无；先停产测再拆控件。
 */
FactoryPanel::~FactoryPanel()
{
    stopAndJoin();
}

/*
 * 按源码比例拼上下分栏：参数卡只按内容高度铺开，多出来的空间留在卡片外
 * （对齐源码的 pack(fill=X)）。参数：无。返回：装好的上下分栏。
 */
QWidget *FactoryPanel::buildBody()
{
    QSplitter *body = new QSplitter(Qt::Vertical, this);
    body->setObjectName(QStringLiteral("factorySplitter"));
    QWidget *paramHolder = new QWidget(this);
    QVBoxLayout *paramLayout = new QVBoxLayout(paramHolder);
    paramLayout->setContentsMargins(0, 0, 0, 0);
    paramLayout->addWidget(buildParamCard());
    paramLayout->addStretch(1);
    paramHolder->setMinimumHeight(190);
    body->addWidget(paramHolder);
    body->addWidget(buildLowerArea());
    /* 源码上下比例 0.30 : 0.70 (serial_page.py:4755)。 */
    body->setStretchFactor(0, 30);
    body->setStretchFactor(1, 70);
    body->setSizes({300, 700});
    return body;
}

/*
 * 读配置回填两个输入框。参数：无。返回：无 (serial_page.py:4022-4029)。
 */
void FactoryPanel::loadConfig()
{
    settings::FactoryConfig config = settings::defaultFactoryConfig();
    QString error;
    /* 业务条件：没有配置文件或文件坏掉都静默用空值，源码同样忽略异常 (serial_page.py:4028-4029)。 */
    if (!settings::loadFactoryConfig(m_configFile, &config, &error))
    {
        config = settings::defaultFactoryConfig();
    }
    m_ssidEdit->setText(config.wifiSsid);
    m_pwdEdit->setText(config.wifiPassword);
}

/*
 * 换配置文件路径。参数：path 绝对路径。返回：无。
 */
void FactoryPanel::setConfigFile(const QString &path)
{
    m_configFile = path;
}

/*
 * 开关模态提示框。参数：enabled 为假即关闭。返回：无。
 */
void FactoryPanel::setDialogsEnabled(bool enabled)
{
    m_dialogsEnabled = enabled;
}

/*
 * 最近一次提示框文案。参数：无。返回：「标题|正文」，没提示过是空串。
 */
QString FactoryPanel::lastNotice() const
{
    return m_lastNotice;
}

/*
 * 这一轮是否在跑。参数：无。返回：布尔。
 */
bool FactoryPanel::isTestRunning() const
{
    return m_running;
}

/*
 * 外部中止当前这一轮。参数：无。返回：无；只置取消标志，界面收尾仍由 drainEvents 走 finish 事件。
 */
void FactoryPanel::abortRunningTest()
{
    /* 业务条件：没有在跑的一轮，没什么可中止的。 */
    if (m_run == nullptr)
    {
        return;
    }
    m_run->cancelled.store(true);
    wakeManual(*m_run);
}

/*
 * 造参数卡。参数：无。返回：徽章、两个输入框、四个按钮与状态行装好的卡片。
 */
QWidget *FactoryPanel::buildParamCard()
{
    widgets::Card *card = new widgets::Card(QStringLiteral("card"), QStringLiteral("border_soft"), this);
    card->setObjectName(QStringLiteral("factoryParamCard"));
    QVBoxLayout *layout = new QVBoxLayout(card);
    layout->setContentsMargins(12, 12, 12, 12);
    layout->setSpacing(8);
    layout->addLayout(buildHeadRow(card));
    layout->addLayout(buildWifiRow(card));
    layout->addLayout(buildActionRow(card));
    layout->addLayout(buildStateRow(card));
    return card;
}

/*
 * 造参数卡标题行：左边分组标题，右边总判定徽章（8 字宽、大号加粗）。
 * 参数：card 承载它的卡片。返回：横向布局 (serial_page.py:4764-4772)。
 */
QHBoxLayout *FactoryPanel::buildHeadRow(QWidget *card)
{
    QHBoxLayout *head = new QHBoxLayout;
    head->addWidget(widgets::sectionTitle(QStringLiteral("产测参数"), QStringLiteral("card"), card));
    head->addStretch(1);
    m_verdictLabel = new QLabel(QStringLiteral("未测试"), card);
    m_verdictLabel->setObjectName(QStringLiteral("factoryVerdictLabel"));
    m_verdictLabel->setFont(widgets::theme::uiFont(widgets::theme::FS_LG, true));
    m_verdictLabel->setFixedWidth(QFontMetrics(m_verdictLabel->font()).averageCharWidth() * 8);
    /* 未测试时徽章是 muted (serial_page.py:4771)；记住角色，换配色时同色重刷。 */
    m_verdictRole = QStringLiteral("muted");
    paintRole(m_verdictLabel, m_verdictRole);
    head->addWidget(m_verdictLabel);
    return head;
}

/*
 * 造 WiFi 参数行：名称与密码各一个 22 字宽的输入框，密码按源码不掩码。
 * 参数：card 承载它的卡片。返回：横向布局 (serial_page.py:4777-4784)。
 */
QHBoxLayout *FactoryPanel::buildWifiRow(QWidget *card)
{
    QHBoxLayout *wifiRow = new QHBoxLayout;
    wifiRow->addWidget(makeCaption(QStringLiteral("WiFi 名"), card));
    m_ssidEdit = widgets::entry(card);
    m_ssidEdit->setObjectName(QStringLiteral("factorySsidEdit"));
    m_ssidEdit->setFixedWidth(QFontMetrics(m_ssidEdit->font()).averageCharWidth() * kEntryChars);
    wifiRow->addWidget(m_ssidEdit);
    wifiRow->addSpacing(widgets::theme::SP_MD);
    wifiRow->addWidget(makeCaption(QStringLiteral("密码"), card));
    m_pwdEdit = widgets::entry(card);
    m_pwdEdit->setObjectName(QStringLiteral("factoryPasswordEdit"));
    m_pwdEdit->setFixedWidth(QFontMetrics(m_pwdEdit->font()).averageCharWidth() * kEntryChars);
    wifiRow->addWidget(m_pwdEdit);
    wifiRow->addStretch(1);
    return wifiRow;
}

/*
 * 造操作行：启动产测、两个初始禁用的人工判定、恢复出厂。
 * 参数：card 承载它的卡片。返回：横向布局 (serial_page.py:4789-4803)。
 */
QHBoxLayout *FactoryPanel::buildActionRow(QWidget *card)
{
    QHBoxLayout *actionRow = new QHBoxLayout;
    m_startButton = new widgets::RoundedButton(QStringLiteral("启动产测"),
                                              widgets::RoundedButton::Primary, card);
    m_startButton->setObjectName(QStringLiteral("factoryStartButton"));
    m_okButton = new widgets::RoundedButton(QStringLiteral("✓ 正常"),
                                            widgets::RoundedButton::Primary, card);
    m_okButton->setObjectName(QStringLiteral("factoryOkButton"));
    m_okButton->setEnabled(false);
    m_ngButton = new widgets::RoundedButton(QStringLiteral("✗ 异常"),
                                            widgets::RoundedButton::Danger, card);
    m_ngButton->setObjectName(QStringLiteral("factoryNgButton"));
    m_ngButton->setEnabled(false);
    m_resetButton = new widgets::RoundedButton(QStringLiteral("恢复出厂设置"),
                                               widgets::RoundedButton::Ghost, card);
    m_resetButton->setObjectName(QStringLiteral("factoryResetButton"));
    actionRow->addWidget(m_startButton);
    actionRow->addSpacing(widgets::theme::SP_SM);
    actionRow->addWidget(m_okButton);
    actionRow->addSpacing(widgets::theme::SP_XS);
    actionRow->addWidget(m_ngButton);
    actionRow->addSpacing(widgets::theme::SP_MD);
    actionRow->addWidget(m_resetButton);
    actionRow->addStretch(1);
    return actionRow;
}

/*
 * 造状态行：左侧版本与 WiFi 汇总，右侧人工提示（换行宽 420）。
 * 参数：card 承载它的卡片。返回：横向布局 (serial_page.py:4805-4817)。
 */
QHBoxLayout *FactoryPanel::buildStateRow(QWidget *card)
{
    QHBoxLayout *stateRow = new QHBoxLayout;
    m_summaryLabel = new QLabel(QStringLiteral("版本 —  ·  WiFi —"), card);
    m_summaryLabel->setObjectName(QStringLiteral("factorySummaryLabel"));
    m_summaryLabel->setFont(widgets::theme::uiFont(widgets::theme::FS_SM));
    paintRole(m_summaryLabel, QStringLiteral("muted"));
    m_manualHintLabel = new QLabel(QStringLiteral("(回环步骤时启用)"), card);
    m_manualHintLabel->setObjectName(QStringLiteral("factoryManualHintLabel"));
    m_manualHintLabel->setFont(widgets::theme::uiFont(widgets::theme::FS_SM));
    paintRole(m_manualHintLabel, QStringLiteral("faint"));
    m_manualHintLabel->setWordWrap(true);
    m_manualHintLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_manualHintLabel->setMaximumWidth(kHintWrapPx);
    stateRow->addWidget(m_summaryLabel);
    stateRow->addSpacing(widgets::theme::SP_LG);
    stateRow->addWidget(m_manualHintLabel);
    stateRow->addStretch(1);
    return stateRow;
}

/*
 * 造判定结果卡。参数：无。返回：五行「圆点 + 步骤名 + 状态」装好的卡片。
 */
QWidget *FactoryPanel::buildResultCard()
{
    widgets::Card *card = new widgets::Card(QStringLiteral("card"), QStringLiteral("border_soft"), this);
    card->setObjectName(QStringLiteral("factoryResultCard"));
    QVBoxLayout *layout = new QVBoxLayout(card);
    layout->setContentsMargins(12, 12, 12, 12);
    layout->setSpacing(6);
    layout->addWidget(widgets::sectionTitle(QStringLiteral("判定结果"), QStringLiteral("card"), card));

    QGridLayout *grid = new QGridLayout;
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(8);
    grid->setColumnStretch(2, 1);   /* 只有状态列随窗口拉伸，圆点与名称列不动 */
    for (int row = 0; row < kStepCount; ++row)
    {
        addStepRow(grid, row, QString::fromLatin1(kStepDefs[row].key),
                   QString::fromUtf8(kStepDefs[row].name));
    }
    layout->addLayout(grid);
    layout->addStretch(1);
    card->setMinimumWidth(300);
    return card;
}

/*
 * 造产测日志卡。参数：无。返回：标题 + 只读文本框装好的卡片。
 */
QWidget *FactoryPanel::buildLogCard()
{
    widgets::Card *card = new widgets::Card(QStringLiteral("card"), QStringLiteral("border_soft"), this);
    card->setObjectName(QStringLiteral("factoryLogCard"));
    QVBoxLayout *layout = new QVBoxLayout(card);
    layout->setContentsMargins(12, 10, 12, 12);
    layout->setSpacing(6);

    QLabel *title = new QLabel(QStringLiteral("产测日志"), card);
    title->setObjectName(QStringLiteral("factoryLogTitle"));
    title->setFont(widgets::theme::uiFont(widgets::theme::FS_MD, true));
    layout->addWidget(title);

    m_logView = new QPlainTextEdit(card);
    m_logView->setObjectName(QStringLiteral("factoryLogView"));
    m_logView->setReadOnly(true);
    m_logView->setFont(widgets::theme::monoFont(widgets::theme::FS_BASE));
    m_logView->setFrameShape(QFrame::NoFrame);
    layout->addWidget(m_logView, 1);
    card->setMinimumWidth(360);
    return card;
}

/*
 * 造下半区。参数：无。返回：判定结果与日志左右排列的容器。
 */
QWidget *FactoryPanel::buildLowerArea()
{
    QSplitter *lower = new QSplitter(Qt::Horizontal, this);
    lower->setObjectName(QStringLiteral("factoryLowerSplitter"));
    lower->addWidget(buildResultCard());
    lower->addWidget(buildLogCard());
    /* 源码左右比例 0.36 : 0.64 (serial_page.py:4820-4822)。 */
    lower->setStretchFactor(0, 36);
    lower->setStretchFactor(1, 64);
    lower->setSizes({360, 640});
    lower->setMinimumHeight(196);
    return lower;
}

/*
 * 加一行判定结果。参数：grid 结果表，row 行号，key 步骤键，name 步骤文案。返回：无。
 */
void FactoryPanel::addStepRow(QGridLayout *grid, int row, const QString &key, const QString &name)
{
    QLabel *dot = new QLabel(QStringLiteral("●"), this);
    dot->setObjectName(QStringLiteral("factoryDot_") + key);
    dot->setFont(widgets::theme::uiFont(widgets::theme::FS_BASE));
    grid->addWidget(dot, row, 0, Qt::AlignLeft | Qt::AlignVCenter);

    QLabel *caption = new QLabel(name, this);
    caption->setObjectName(QStringLiteral("factoryStepName_") + key);
    caption->setFont(widgets::theme::uiFont(widgets::theme::FS_BASE));
    grid->addWidget(caption, row, 1, Qt::AlignLeft | Qt::AlignVCenter);

    QLabel *state = new QLabel(QStringLiteral("—"), this);
    state->setObjectName(QStringLiteral("factoryStep_") + key);
    state->setFont(widgets::theme::uiFont(widgets::theme::FS_BASE));
    grid->addWidget(state, row, 2, Qt::AlignLeft | Qt::AlignVCenter);

    /* 初始两列都是 muted，启动产测后才转 faint/warn/ok/danger (serial_page.py:4839-4853)。 */
    paintRole(dot, QStringLiteral("muted"));
    paintRole(state, QStringLiteral("muted"));
    m_stepDots.insert(key, dot);
    m_stepLabels.insert(key, state);
    m_stepRoles.insert(key, QStringLiteral("muted"));
}

/*
 * 存产测配置。参数：无。返回：无；失败只写监视日志 (serial_page.py:4031-4038)。
 */
void FactoryPanel::saveConfig()
{
    settings::FactoryConfig config;
    config.wifiSsid = m_ssidEdit->text().trimmed();
    config.wifiPassword = m_pwdEdit->text();
    QString error;
    /* 业务条件：写文件失败只提示一句，不打断产测，源码同样不弹窗。 */
    if (!settings::saveFactoryConfig(m_configFile, config, &error))
    {
        m_bus->log(joytool::LogLevel::Monitor, QStringLiteral("!! 保存产测配置失败: ") + error);
    }
}

/*
 * 启动前置校验：空值、超长、串口被别的任务占用、串口未连接都拒绝并弹提示。
 * 参数：ssid 已去首尾空格，pwd 原值。返回：true 表示可以启动。
 */
bool FactoryPanel::validateStart(const QString &ssid, const QString &pwd)
{
    /* 业务条件：WiFi 名或密码为空都拒绝启动（源码先去 ssid 首尾空格再判空）。 */
    if (ssid.isEmpty() || pwd.isEmpty())
    {
        notice(Notice::Error, QStringLiteral("产测"), QStringLiteral("请先填写 WiFi 名和密码"));
        return false;
    }
    /* 业务条件：UTF-8 字节数超上限拒绝：WiFi 名 31 字节、密码 63 字节 (serial_page.py:4952-4957)。 */
    if (ssid.toUtf8().size() > kSsidMaxBytes)
    {
        notice(Notice::Error, QStringLiteral("产测"),
               QStringLiteral("WiFi 名超长 (UTF-8 最多 %1 字节)").arg(kSsidMaxBytes));
        return false;
    }
    if (pwd.toUtf8().size() > kPwdMaxBytes)
    {
        notice(Notice::Error, QStringLiteral("产测"),
               QStringLiteral("WiFi 密码超长 (最多 %1 字节)").arg(kPwdMaxBytes));
        return false;
    }
    /* 业务条件：编译/烧录或 US673 升级正在占着串口，产测不许启动 (serial_page.py:4958-4960)。 */
    const PortActivityFlags activity = pages::portActivity();
    if (activity.testFlag(PortActivityFlag::Tool) || activity.testFlag(PortActivityFlag::Upgrade))
    {
        notice(Notice::Warning, QStringLiteral("产测"),
               QStringLiteral("有编译/烧录/US673 升级任务在运行, 请稍候"));
        return false;
    }
    /* 业务条件：串口没连上就不启动，产测命令没地方发 (serial_page.py:4961-4963)。 */
    if (!m_bus->isOpen())
    {
        notice(Notice::Warning, QStringLiteral("产测"), QStringLiteral("串口未连接, 请先在调试界面连接设备"));
        return false;
    }
    return true;
}

/*
 * 启动/停止产测。参数：无。返回：无 (serial_page.py:4942-4989)。
 */
void FactoryPanel::toggleFactory()
{
    /* 业务条件：已经在跑，这一下就是请求停止，不重启流程。 */
    if (m_running)
    {
        requestStop();
        return;
    }
    const QString ssid = m_ssidEdit->text().trimmed();
    const QString pwd = m_pwdEdit->text();
    if (!validateStart(ssid, pwd))
    {
        return;
    }
    saveConfig();
    resetRunUi();
    launchRun(ssid, pwd);
}

/*
 * 起子线程跑这一轮。参数：ssid 已去空格，pwd 原值。返回：无。
 */
void FactoryPanel::launchRun(const QString &ssid, const QString &pwd)
{
    /* 上一轮的线程若还没收掉，先等它退出，免得两轮同时抢串口。 */
    if (m_worker.joinable())
    {
        stopAndJoin();
    }
    m_run = std::make_shared<FactoryRun>();
    m_running = true;
    m_startButton->setText(QStringLiteral("停止产测"));
    emit testRunningChanged(true);
    /* worker 只拿总线与本轮状态，不拿 this：页面销毁时它也不会碰到控件。 */
    m_worker = spawnWorker(m_bus, m_run, ssid, pwd);
}

/*
 * 请求停止这一轮。参数：无。返回：无 (serial_page.py:4942-4946)。
 */
void FactoryPanel::requestStop()
{
    /* 业务条件：没有在跑的一轮，点了也不该记一条停止日志。 */
    if (m_run == nullptr)
    {
        return;
    }
    abortRunningTest();
    /* 这条走监视页日志（_emit_monitor），不是产测日志框。 */
    m_bus->log(joytool::LogLevel::Monitor, QStringLiteral("=== 请求停止产测 ==="));
}

/*
 * 恢复出厂设置。参数：无。返回：无 (serial_page.py:5066-5082)。
 */
void FactoryPanel::resetFactory()
{
    /* 业务条件：先看串口，再看是否正在产测，最后才问用户——顺序与源码一致。 */
    if (!m_bus->isOpen())
    {
        notice(Notice::Warning, QStringLiteral("恢复出厂"),
               QStringLiteral("串口未连接, 请先在调试界面连接设备"));
        return;
    }
    /* 业务条件：产测运行中不许下发 0x0203，设备一重启这轮就废了。 */
    if (m_running)
    {
        notice(Notice::Warning, QStringLiteral("恢复出厂"),
               QStringLiteral("产测进行中, 请先停止产测再操作"));
        return;
    }
    /* 业务条件：用户点「否」就到此为止，一帧都不发。 */
    if (!notice(Notice::Question, QStringLiteral("恢复出厂设置"),
                QStringLiteral("将向设备下发恢复出厂 (0x0203), 设备会立即重启并清除配置。\n确认执行?")))
    {
        return;
    }
    /* 不等回包：设备收到就重启，等重连太慢 (serial_page.py:5078-5080)。 */
    if (!m_bus->writeAt(kAidFactoryReset))
    {
        notice(Notice::Error, QStringLiteral("恢复出厂"), QStringLiteral("发送失败: 串口未打开"));
        return;
    }
    m_bus->log(joytool::LogLevel::Monitor,
               QStringLiteral("=== 已下发恢复出厂设置 (0203), 设备将重启 ==="));
}

/*
 * 人工判定按钮。参数：normal 为真是「✓ 正常」。返回：无 (serial_page.py:4880-4883)。
 */
void FactoryPanel::answerManual(bool normal)
{
    /* 业务条件：没有在跑的一轮就没有等待方，点了也不留结果。 */
    if (m_run == nullptr)
    {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(m_run->manualLock);
        m_run->manualResult = normal ? 1 : -1;
    }
    wakeManual(*m_run);
}

/*
 * 启动前复位界面。参数：无。返回：无 (serial_page.py:4975-4985)。
 */
void FactoryPanel::resetRunUi()
{
    for (int row = 0; row < kStepCount; ++row)
    {
        applyStep(QString::fromLatin1(kStepDefs[row].key), QStringLiteral("idle"), QStringLiteral("—"));
    }
    applyVerdict(QStringLiteral("testing"));
    m_logView->clear();
    /* 人工提示与两个按钮先回到不可用，等 worker 走到 ⑤ 再打开。 */
    setManualStage(QString());
}
/*
 * 换配色后重刷颜色。参数：无。返回：无。
 */
void FactoryPanel::refreshColors()
{
    for (auto it = m_stepRoles.constBegin(); it != m_stepRoles.constEnd(); ++it)
    {
        paintRole(m_stepLabels.value(it.key()), it.value());
        paintRole(m_stepDots.value(it.key()), it.value());
    }
    paintRole(m_verdictLabel, m_verdictRole);
    paintRole(m_summaryLabel, QStringLiteral("muted"));
    paintRole(m_manualHintLabel, QStringLiteral("faint"));
}

/*
 * 弹一个提示框或在单测里只记账。参数：kind 种类，title 标题，text 正文。
 * 返回：确认框是否选了「是」；错误与警告返回 false。
 */
bool FactoryPanel::notice(Notice kind, const QString &title, const QString &text)
{
    m_lastNotice = title + QStringLiteral("|") + text;
    /* 业务条件：单测关掉弹窗，确认框当「是」处理，好让下发路径也能测。 */
    if (!m_dialogsEnabled)
    {
        return kind == Notice::Question;
    }
    /* 业务条件：二次确认要带回按钮结果，只有它关心是否被点过。 */
    if (kind == Notice::Question)
    {
        return QMessageBox::question(this, title, text, QMessageBox::Yes | QMessageBox::No)
            == QMessageBox::Yes;
    }
    if (kind == Notice::Error)
    {
        QMessageBox::critical(this, title, text);
    }
    else
    {
        QMessageBox::warning(this, title, text);
    }
    return false;
}

/*
 * 置取消标志并等 worker 退出。参数：无。返回：无；退出超时就 detach，worker 只往信箱投事件。
 */
void FactoryPanel::stopAndJoin()
{
    /* 业务条件：还没跑过一轮，没有要等的东西。 */
    if (m_run == nullptr)
    {
        return;
    }
    m_run->cancelled.store(true);
    wakeManual(*m_run);
    if (!m_worker.joinable())
    {
        return;
    }
    QElapsedTimer clock;
    clock.start();
    while (!m_run->finished.load() && clock.elapsed() < kStopWaitMs)
    {
        /* worker 可能正等回包：它的登记请求排在界面线程上，这里转事件循环替它处理。 */
        QCoreApplication::processEvents(QEventLoop::AllEvents, kProcessSliceMs);
    }
    if (m_run->finished.load())
    {
        m_worker.join();
    }
    else
    {
        m_worker.detach();
    }
}
}
