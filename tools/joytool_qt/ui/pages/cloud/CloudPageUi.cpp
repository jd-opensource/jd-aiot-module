// CloudPage 的第 5 个翻译单元：四张卡的界面搭建（凭据/对话/合成/日志）与底部状态条。

#include "pages/cloud/CloudPage.h"

#include <QComboBox>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabBar>
#include <QTextEdit>
#include <QVBoxLayout>

namespace
{
// 控制区与日志区的最小高度（像素，cloud_page.py:40-41）。
constexpr int kControlsMinHeight = 260;
constexpr int kLogMinHeight = 140;
// 走查用的间距，对齐 theme.py 的 SP_XS/SP_SM/SP_MD/SP_LG。
constexpr int kSpaceXs = 4;
constexpr int kSpaceSm = 8;
constexpr int kSpaceMd = 12;
constexpr int kSpaceLg = 16;
// 音调下拉范围 -5..5（cloud_page.py:181）。
constexpr int kPitchFirst = -5;
constexpr int kPitchLast = 5;
// 两个文本框 3 行高的近似像素（cloud_page.py:644、747 的 height=3）。
constexpr int kChatInputMinHeight = 62;
// 合成文本框按 3 行高封顶，窗口变高时多出来的空间留给对话卡（cloud_page.py:610-613）。
constexpr int kSynthTextMaxHeight = 96;
// 参数区小输入框的最大宽度，对齐源码的 width=6（cloud_page.py:790）。
constexpr int kParamEntryWidth = 64;
// 参数区下拉框最小宽度，避免中文名被截成「立 (0)」（cloud_page.py:784-814 的 width）。
constexpr int kVoiceComboWidth = 170;
constexpr int kEmotionComboWidth = 110;
constexpr int kPitchComboWidth = 70;
constexpr int kSampleRateComboWidth = 90;
// 参数区里用来吃掉多余宽度的空列（放在采样率右边，源码没有对应控件）。
constexpr int kParamStretchColumn = 8;
// 状态圆点直径（theme.SP_XS 上下留白里的 10 像素）。
constexpr int kStatusDotSize = 10;
// 情绪下拉：官方 TTS 工具的 emo 参数 (cloud_page.py:179-180)。
struct EmotionItem
{
    const char *code;   // 括号里的数字
    const char *name;   // 中文名
};

const EmotionItem kEmotions[] =
{
    {"0", "中立"},
    {"1", "高兴"},
    {"2", "恐惧"},
    {"3", "悲伤"},
    {"4", "愤怒"},
    {"5", "厌恶"},
    {"6", "惊讶"},
};

// 采样率四档 (cloud_page.py:797-801)。
const char *const kSampleRates[] = {"8000", "16000", "24000", "32000"};
}

namespace pages
{
// ---- 界面搭建 -------------------------------------------------------------

// 一张卡：圆角框 + 纵向内容区，bodyLayout 返回给调用方往里放控件。
QWidget *CloudPage::buildCard(const QString &objectName, QVBoxLayout **bodyLayout)
{
    QFrame *card = new QFrame(this);
    card->setObjectName(objectName);
    card->setFrameShape(QFrame::NoFrame);
    QVBoxLayout *layout = new QVBoxLayout(card);
    layout->setContentsMargins(kSpaceMd, kSpaceMd, kSpaceMd, kSpaceMd);
    layout->setSpacing(kSpaceSm);
    *bodyLayout = layout;
    return card;
}

// 卡片标题标签，字号加粗（theme.FS_MD + bold）。
QLabel *CloudPage::makeTitleLabel(const QString &text)
{
    QLabel *label = new QLabel(text, this);
    label->setObjectName(QStringLiteral("cloudCardTitle"));
    return label;
}

// 右对齐的浅色提示文字（theme.FS_XS + faint）。
QLabel *CloudPage::makeHintLabel(const QString &text)
{
    QLabel *label = new QLabel(text, this);
    label->setObjectName(QStringLiteral("cloudHint"));
    return label;
}

// 参数区字段名，浅色小字（cloud_page.py:766-779）。
QLabel *CloudPage::makeFieldLabel(const QString &text)
{
    QLabel *label = new QLabel(text, this);
    label->setObjectName(QStringLiteral("cloudFieldLabel"));
    return label;
}

// 凭据卡：标题行固定显示 botId 与「显示凭据」，展开后是 7 个字段（FB-380..385）。
QWidget *CloudPage::buildCredentialCard()
{
    QVBoxLayout *body = nullptr;
    QWidget *card = buildCard(QStringLiteral("cloudCredentialCard"), &body);

    QHBoxLayout *header = new QHBoxLayout();
    header->setSpacing(kSpaceMd);
    m_botIdLabel = new QLabel(QStringLiteral("botId: 未获取"), card);
    m_botIdLabel->setObjectName(QStringLiteral("cloudBotIdLabel"));
    m_credentialChip = new QPushButton(QStringLiteral("显示凭据"), card);
    m_credentialChip->setObjectName(QStringLiteral("cloudCredentialChip"));
    m_credentialChip->setCheckable(true);
    connect(m_credentialChip, &QPushButton::clicked, this, &CloudPage::toggleCredentialArea);
    header->addWidget(makeTitleLabel(QStringLiteral("JOYINSIDE 凭据")));
    header->addWidget(m_botIdLabel);
    header->addStretch(1);
    header->addWidget(m_credentialChip);
    body->addLayout(header);

    m_credentialFrame = buildCredentialBody(card);
    m_credentialFrame->setVisible(false);
    body->addWidget(m_credentialFrame);
    return card;
}

// 凭据折叠区：7 行「标签 + 输入框」与三个动作按钮（cloud_page.py:522-552）。
QWidget *CloudPage::buildCredentialBody(QWidget *parent)
{
    QWidget *frame = new QWidget(parent);
    frame->setObjectName(QStringLiteral("cloudCredentialBody"));
    QVBoxLayout *layout = new QVBoxLayout(frame);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(kSpaceXs);

    QGridLayout *grid = new QGridLayout();
    grid->setHorizontalSpacing(kSpaceSm);
    grid->setVerticalSpacing(kSpaceXs);
    grid->setColumnStretch(1, 1);
    // 七个字段的键名与标签都由 credentialKeys/credentialLabels 给出（同一张表，顺序一致）。
    const QStringList keys = credentialKeys();
    const QStringList labels = credentialLabels();
    for (int row = 0; row < keys.size(); ++row)
    {
        QLineEdit *entry = new QLineEdit(frame);
        entry->setObjectName(QStringLiteral("cloudCredential_%1").arg(keys.at(row)));
        grid->addWidget(makeFieldLabel(labels.at(row)), row, 0);
        grid->addWidget(entry, row, 1);
        m_credentialInputs.append(entry);
        m_credentialKeys.append(keys.at(row));
    }
    layout->addLayout(grid);
    layout->addLayout(buildCredentialActions(frame));
    return frame;
}

// 凭据动作行：保存、重新加载、清除 botId，右侧固定提示（cloud_page.py:537-552）。
QHBoxLayout *CloudPage::buildCredentialActions(QWidget *parent)
{
    QHBoxLayout *actions = new QHBoxLayout();
    actions->setSpacing(kSpaceSm);
    QPushButton *save = new QPushButton(QStringLiteral("保存凭据"), parent);
    save->setObjectName(QStringLiteral("cloudSaveCredentialsButton"));
    QPushButton *reload = new QPushButton(QStringLiteral("重新加载"), parent);
    reload->setObjectName(QStringLiteral("cloudReloadCredentialsButton"));
    QPushButton *clear = new QPushButton(QStringLiteral("清除 botId"), parent);
    clear->setObjectName(QStringLiteral("cloudClearBotIdButton"));
    connect(save, &QPushButton::clicked, this, &CloudPage::saveCredentials);
    connect(reload, &QPushButton::clicked, this, &CloudPage::reloadCredentials);
    connect(clear, &QPushButton::clicked, this, &CloudPage::clearBotId);
    actions->addWidget(save);
    actions->addWidget(reload);
    actions->addWidget(clear);
    actions->addWidget(makeHintLabel(QStringLiteral("换产品时需清除旧 botId 重新获取")));
    actions->addStretch(1);
    return actions;
}

// 对话卡：连接行、文字输入框、发送/打断动作行（cloud_page.py:600-668）。
QWidget *CloudPage::buildChatCard()
{
    QVBoxLayout *body = nullptr;
    QWidget *card = buildCard(QStringLiteral("cloudChatCard"), &body);

    QHBoxLayout *header = new QHBoxLayout();
    header->addWidget(makeTitleLabel(QStringLiteral("文字对话")));
    header->addStretch(1);
    header->addWidget(makeHintLabel(QStringLiteral("回车发送，Shift+回车换行")));
    body->addLayout(header);
    body->addLayout(buildConnectRow(card));

    m_chatInput = new QTextEdit(card);
    m_chatInput->setObjectName(QStringLiteral("cloudChatInput"));
    m_chatInput->setAcceptRichText(false);
    m_chatInput->setLineWrapMode(QTextEdit::WidgetWidth);
    m_chatInput->setMinimumHeight(kChatInputMinHeight);
    body->addWidget(m_chatInput, 1);

    QHBoxLayout *actions = new QHBoxLayout();
    actions->setSpacing(kSpaceSm);
    m_sendButton = new QPushButton(QStringLiteral("发送"), card);
    m_sendButton->setObjectName(QStringLiteral("cloudSendButton"));
    m_interruptButton = new QPushButton(QStringLiteral("打断"), card);
    m_interruptButton->setObjectName(QStringLiteral("cloudInterruptButton"));
    connect(m_sendButton, &QPushButton::clicked, this, &CloudPage::sendTextChat);
    connect(m_interruptButton, &QPushButton::clicked, this, &CloudPage::interruptReply);
    actions->addWidget(m_sendButton);
    actions->addWidget(m_interruptButton);
    actions->addStretch(1);
    body->addLayout(actions);
    return card;
}

// 连接行：连接、断开两个按钮与链路状态（cloud_page.py:627-640）。
QHBoxLayout *CloudPage::buildConnectRow(QWidget *parent)
{
    QHBoxLayout *row = new QHBoxLayout();
    row->setSpacing(kSpaceSm);
    m_connectButton = new QPushButton(QStringLiteral("连接"), parent);
    m_connectButton->setObjectName(QStringLiteral("cloudConnectButton"));
    QPushButton *disconnect = new QPushButton(QStringLiteral("断开"), parent);
    disconnect->setObjectName(QStringLiteral("cloudDisconnectButton"));
    m_linkPill = new QLabel(QStringLiteral("未连接"), parent);
    m_linkPill->setObjectName(QStringLiteral("cloudLinkPill"));
    connect(m_connectButton, &QPushButton::clicked, this, &CloudPage::connectCloud);
    connect(disconnect, &QPushButton::clicked, this, &CloudPage::disconnectCloud);
    row->addWidget(m_connectButton);
    row->addWidget(disconnect);
    row->addWidget(m_linkPill);
    row->addStretch(1);
    return row;
}

// 合成卡：动作行、文本框、用法说明与参数区（cloud_page.py:703-824）。
QWidget *CloudPage::buildSynthCard()
{
    QVBoxLayout *body = nullptr;
    QWidget *card = buildCard(QStringLiteral("cloudSynthCard"), &body);

    QHBoxLayout *header = new QHBoxLayout();
    header->addWidget(makeTitleLabel(QStringLiteral("TTS 合成")));
    header->addStretch(1);
    header->addWidget(makeHintLabel(QStringLiteral("结果保存到 mp3/ 目录")));
    body->addLayout(header);
    body->addLayout(buildSynthActions(card));

    m_synthText = new QTextEdit(card);
    m_synthText->setObjectName(QStringLiteral("cloudSynthText"));
    m_synthText->setAcceptRichText(false);
    m_synthText->setLineWrapMode(QTextEdit::WidgetWidth);
    m_synthText->setMinimumHeight(kChatInputMinHeight);
    m_synthText->setMaximumHeight(kSynthTextMaxHeight);
    body->addWidget(m_synthText);
    body->addWidget(makeHintLabel(QStringLiteral("批量合成: 每行一条文本, 逐条合成保存")));
    body->addLayout(buildSynthParams(card));
    return card;
}

// 合成动作行：合成、批量合成、试听与右侧状态文字（cloud_page.py:727-742）。
QHBoxLayout *CloudPage::buildSynthActions(QWidget *parent)
{
    QHBoxLayout *actions = new QHBoxLayout();
    actions->setSpacing(kSpaceSm);
    QPushButton *single = new QPushButton(QStringLiteral("合成"), parent);
    single->setObjectName(QStringLiteral("cloudSynthButton"));
    QPushButton *batch = new QPushButton(QStringLiteral("批量合成"), parent);
    batch->setObjectName(QStringLiteral("cloudBatchSynthButton"));
    QPushButton *preview = new QPushButton(QStringLiteral("试听"), parent);
    preview->setObjectName(QStringLiteral("cloudPreviewButton"));
    m_synthStatus = new QLabel(QString(), parent);
    m_synthStatus->setObjectName(QStringLiteral("cloudSynthStatus"));
    connect(single, &QPushButton::clicked, this, [this]() { beginSynth(false); });
    connect(batch, &QPushButton::clicked, this, [this]() { beginSynth(true); });
    connect(preview, &QPushButton::clicked, this, &CloudPage::previewLastSynth);
    actions->addWidget(single);
    actions->addWidget(batch);
    actions->addWidget(preview);
    actions->addWidget(m_synthStatus, 1);
    return actions;
}

// 参数区两行：音色/音量/语速/采样率，音调/情绪与引擎参数说明（cloud_page.py:781-818）。
QGridLayout *CloudPage::buildSynthParams(QWidget *parent)
{
    QGridLayout *grid = new QGridLayout();
    grid->setHorizontalSpacing(kSpaceMd);
    grid->setVerticalSpacing(kSpaceXs);
    // 参数只占左边，多余宽度留给末尾的空列，字段之间才不会出现大片空白。
    grid->setColumnStretch(kParamStretchColumn, 1);
    addTimbreRow(grid, parent);
    addEmotionRow(grid, parent);
    return grid;
}

// 参数区第一行：音色、音量、语速、采样率（cloud_page.py:781-801）。
void CloudPage::addTimbreRow(QGridLayout *grid, QWidget *parent)
{
    m_voiceCombo = new QComboBox(parent);
    m_voiceCombo->setObjectName(QStringLiteral("cloudVoiceCombo"));
    m_voiceCombo->setEditable(true);
    m_voiceCombo->setMinimumWidth(kVoiceComboWidth);
    m_voiceCombo->addItems(timbreLabels());
    m_voiceCombo->setCurrentText(QStringLiteral("小犀 (40228)"));
    m_volumeEdit = makeParamEntry(parent, QStringLiteral("cloudVolumeEdit"), QStringLiteral("5"));
    m_speedEdit = makeParamEntry(parent, QStringLiteral("cloudSpeedEdit"), QStringLiteral("1.0"));
    m_sampleRateCombo = new QComboBox(parent);
    m_sampleRateCombo->setObjectName(QStringLiteral("cloudSampleRateCombo"));
    m_sampleRateCombo->setMinimumWidth(kSampleRateComboWidth);
    for (const char *rate : kSampleRates)
    {
        m_sampleRateCombo->addItem(QLatin1String(rate));
    }
    m_sampleRateCombo->setCurrentText(QStringLiteral("16000"));

    grid->addWidget(makeFieldLabel(QStringLiteral("音色")), 0, 0);
    grid->addWidget(m_voiceCombo, 0, 1);
    grid->addWidget(makeFieldLabel(QStringLiteral("音量0.5-10")), 0, 2);
    grid->addWidget(m_volumeEdit, 0, 3);
    grid->addWidget(makeFieldLabel(QStringLiteral("语速0.8-1.2")), 0, 4);
    grid->addWidget(m_speedEdit, 0, 5);
    grid->addWidget(makeFieldLabel(QStringLiteral("采样率")), 0, 6);
    grid->addWidget(m_sampleRateCombo, 0, 7);
}

// 参数区第二行：音调、情绪与引擎参数说明（cloud_page.py:803-818）。
void CloudPage::addEmotionRow(QGridLayout *grid, QWidget *parent)
{
    m_pitchCombo = new QComboBox(parent);
    m_pitchCombo->setObjectName(QStringLiteral("cloudPitchCombo"));
    m_pitchCombo->setMinimumWidth(kPitchComboWidth);
    for (int value = kPitchFirst; value <= kPitchLast; ++value)
    {
        m_pitchCombo->addItem(QString::number(value));
    }
    m_pitchCombo->setCurrentText(QStringLiteral("0"));
    m_emotionCombo = new QComboBox(parent);
    m_emotionCombo->setObjectName(QStringLiteral("cloudEmotionCombo"));
    m_emotionCombo->setEditable(true);
    m_emotionCombo->setMinimumWidth(kEmotionComboWidth);
    for (const EmotionItem &item : kEmotions)
    {
        m_emotionCombo->addItem(QStringLiteral("%1 (%2)")
                                    .arg(QString::fromUtf8(item.name), QLatin1String(item.code)));
    }
    m_emotionCombo->setCurrentText(QStringLiteral("中立 (0)"));

    grid->addWidget(makeFieldLabel(QStringLiteral("音调-5~5")), 1, 0);
    grid->addWidget(m_pitchCombo, 1, 1);
    grid->addWidget(makeFieldLabel(QStringLiteral("情绪")), 1, 2);
    grid->addWidget(m_emotionCombo, 1, 3);
    grid->addWidget(makeHintLabel(QStringLiteral("(音调/情绪为官方引擎参数, WS 协议未公开, 可能不生效)")),
                    1, 4, 1, 4);
}

// 参数区的小输入框，宽 6 列（cloud_page.py:790-796）。
QLineEdit *CloudPage::makeParamEntry(QWidget *parent, const QString &objectName, const QString &text)
{
    QLineEdit *entry = new QLineEdit(parent);
    entry->setObjectName(objectName);
    entry->setMaximumWidth(kParamEntryWidth);
    entry->setText(text);
    return entry;
}

// 日志卡：分页标签 + 两页日志 + 清空/复制（cloud_page.py:936-1008）。
QWidget *CloudPage::buildLogCard()
{
    QVBoxLayout *body = nullptr;
    QWidget *card = buildCard(QStringLiteral("cloudLogCard"), &body);
    buildLogTabRow(card, body);

    m_logPages = new QStackedWidget(card);
    m_logPages->setObjectName(QStringLiteral("cloudLogPages"));
    m_chatLog = makeLogView(QStringLiteral("cloudChatLog"), m_logPages);
    m_frameLog = makeLogView(QStringLiteral("cloudFrameLog"), m_logPages);
    m_logPages->addWidget(m_chatLog);
    m_logPages->addWidget(m_frameLog);
    body->addWidget(m_logPages, 1);
    m_logTabs->setCurrentIndex(0);
    return card;
}

// 日志卡的表头与分页标签行：标题、说明、两个分页标签与清空/复制按钮（cloud_page.py:951-971）。
void CloudPage::buildLogTabRow(QWidget *card, QVBoxLayout *body)
{
    QHBoxLayout *header = new QHBoxLayout();
    header->addWidget(makeTitleLabel(QStringLiteral("日志")));
    header->addStretch(1);
    header->addWidget(makeHintLabel(QStringLiteral("对话=收发摘要，原始帧=报文原文")));
    body->addLayout(header);

    m_logTabs = new QTabBar(card);
    m_logTabs->setObjectName(QStringLiteral("cloudLogTabs"));
    m_logTabs->setDrawBase(false);
    m_logTabs->addTab(QStringLiteral("对话"));
    m_logTabs->addTab(QStringLiteral("原始帧"));
    QPushButton *clear = new QPushButton(QStringLiteral("清空"), card);
    clear->setObjectName(QStringLiteral("cloudClearLogButton"));
    QPushButton *copy = new QPushButton(QStringLiteral("复制"), card);
    copy->setObjectName(QStringLiteral("cloudCopyLogButton"));
    connect(clear, &QPushButton::clicked, this, &CloudPage::clearCurrentLog);
    connect(copy, &QPushButton::clicked, this, &CloudPage::copyCurrentLog);
    connect(m_logTabs, &QTabBar::currentChanged, this, &CloudPage::showLogTab);

    QHBoxLayout *tabRow = new QHBoxLayout();
    tabRow->setSpacing(kSpaceSm);
    tabRow->addWidget(m_logTabs);
    tabRow->addStretch(1);
    tabRow->addWidget(clear);
    tabRow->addWidget(copy);
    body->addLayout(tabRow);
}

// 一页只读日志框：不换行折叠、按词换行（cloud_page.py:984-990）。
QPlainTextEdit *CloudPage::makeLogView(const QString &objectName, QWidget *parent)
{
    QPlainTextEdit *view = new QPlainTextEdit(parent);
    view->setObjectName(objectName);
    view->setReadOnly(true);
    view->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    return view;
}

// 页面主体：上半控制区（可滚动）+ 下半日志区（cloud_page.py:449-462）。
QWidget *CloudPage::buildBody()
{
    QSplitter *splitter = new QSplitter(Qt::Vertical, this);
    splitter->setObjectName(QStringLiteral("cloudSplitter"));
    splitter->setChildrenCollapsible(false);
    QWidget *controls = buildControlsArea();
    controls->setMinimumHeight(kControlsMinHeight);
    QWidget *log = buildLogCard();
    log->setMinimumHeight(kLogMinHeight);
    splitter->addWidget(controls);
    splitter->addWidget(log);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    return splitter;
}

// 控制区滚动容器：窗口变矮时靠滚动条看全三张卡（cloud_page.py:455-460）。
QWidget *CloudPage::buildControlsArea()
{
    QScrollArea *scroll = new QScrollArea(this);
    scroll->setObjectName(QStringLiteral("cloudControlsScroll"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    QWidget *body = new QWidget(scroll);
    body->setObjectName(QStringLiteral("cloudControlsBody"));
    QVBoxLayout *layout = new QVBoxLayout(body);
    layout->setContentsMargins(kSpaceLg, kSpaceLg, kSpaceSm, kSpaceSm);
    layout->setSpacing(kSpaceMd);
    layout->addWidget(buildCredentialCard());
    layout->addWidget(buildChatCard(), 1);
    layout->addWidget(buildSynthCard());
    scroll->setWidget(body);
    return scroll;
}

// 底部状态条：状态点 + 状态文字，先占住底部（cloud_page.py:442-447）。
void CloudPage::buildStatusBar(QVBoxLayout *pageLayout)
{
    QWidget *bar = new QWidget(this);
    QHBoxLayout *layout = new QHBoxLayout(bar);
    layout->setContentsMargins(kSpaceMd, kSpaceXs, kSpaceMd, kSpaceXs);
    layout->setSpacing(kSpaceSm);
    m_statusDot = new QLabel(bar);
    m_statusDot->setObjectName(QStringLiteral("cloudStatusDot"));
    m_statusDot->setFixedSize(kStatusDotSize, kStatusDotSize);
    m_statusText = new QLabel(QStringLiteral("就绪"), bar);
    m_statusText->setObjectName(QStringLiteral("cloudStatusText"));
    layout->addWidget(m_statusDot);
    layout->addWidget(m_statusText);
    layout->addStretch(1);
    pageLayout->addWidget(bar);
}
}