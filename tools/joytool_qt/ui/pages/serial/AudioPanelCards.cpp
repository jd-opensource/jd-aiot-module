#include "pages/serial/AudioPanelCards.h"

#include <QComboBox>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QSlider>
#include <QSplitter>
#include <QTextDocument>
#include <QTextOption>
#include <QVBoxLayout>

#include "pages/serial/AudioCurveCanvas.h"
#include "pages/serial/AudioPanel.h"
#include "widgets/controls.h"
#include "widgets/theme.h"

/* 音频页控制区五卡与显示区的构建函数：实现从 AudioPanel.cpp 整体搬出，语义未改。 */
namespace pages
{
/*
 * 造上半区：五张卡片放进滚动容器。
 * 参数：无。返回：滚动容器控件。
 */
QWidget *AudioPanel::buildControlArea()
{
    m_audioScroll = new widgets::ScrollFrame(this);
    m_audioScroll->setObjectName(QStringLiteral("audioScroll"));
    m_audioScroll->setMinimumHeight(260);
    /* 源码把滚动区刷成页面底色，卡片才会从背景里浮出来 (serial_page.py:891-902) */
    m_audioScroll->setStyleSheet(
        QStringLiteral("QScrollArea#audioScroll, QWidget#scrollBody { background-color: %1; }")
            .arg(widgets::theme::getColor(QStringLiteral("bg"))));
    QWidget *body = m_audioScroll->body();
    QVBoxLayout *layout = new QVBoxLayout(body);
    layout->setContentsMargins(widgets::theme::SP_SM, widgets::theme::SP_SM, widgets::theme::SP_SM,
                               widgets::theme::SP_SM);
    layout->setSpacing(widgets::theme::SP_MD);
    layout->addWidget(buildVolumeCard(body));
    layout->addWidget(buildGainCard(body));
    layout->addWidget(buildSensitivityCard(body));
    layout->addWidget(buildRecordCard(body));
    layout->addWidget(buildCurveCard(body));
    layout->addStretch(1);
    installWheelForwarding(body);
    return m_audioScroll;
}

/* 音量卡：大号数值 + 说明 + 滑条，拖动只改数值、松手下发 (FB-291) */
QWidget *AudioPanel::buildVolumeCard(QWidget *parent)
{
    widgets::Card *card = new widgets::Card(QStringLiteral("card"), QStringLiteral("border_soft"),
                                            parent);
    card->setObjectName(QStringLiteral("volumeCard"));
    QVBoxLayout *layout = new QVBoxLayout(card);
    layout->setContentsMargins(widgets::theme::SP_MD, widgets::theme::SP_MD,
                               widgets::theme::SP_MD, widgets::theme::SP_MD);
    layout->setSpacing(widgets::theme::SP_SM);
    layout->addWidget(widgets::sectionTitle(QStringLiteral("音量"), QStringLiteral("card"), card));

    QWidget *row = new QWidget(card);
    QHBoxLayout *rowLayout = new QHBoxLayout(row);
    rowLayout->setContentsMargins(0, 0, 0, 0);
    rowLayout->setSpacing(widgets::theme::SP_SM);
    m_volumeValueLabel = new QLabel(QString::number(m_volume), row);
    m_volumeValueLabel->setObjectName(QStringLiteral("volumeValueLabel"));
    m_volumeValueLabel->setFont(widgets::theme::monoFont(widgets::theme::FS_LG, true));
    m_volumeValueLabel->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("accent"))));
    m_volumeValueLabel->setFixedWidth(
        QFontMetrics(m_volumeValueLabel->font()).horizontalAdvance(QStringLiteral("000")) + 6);
    rowLayout->addWidget(m_volumeValueLabel);

    QLabel *caption = new QLabel(QStringLiteral("音量 0~100"), row);
    caption->setObjectName(QStringLiteral("volumeCaptionLabel"));
    caption->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("muted"))));
    rowLayout->addWidget(caption);

    m_volumeSlider = new QSlider(Qt::Horizontal, row);
    m_volumeSlider->setObjectName(QStringLiteral("volumeSlider"));
    m_volumeSlider->setRange(0, 100);
    m_volumeSlider->setValue(m_volume);
    rowLayout->addWidget(m_volumeSlider, 1);
    layout->addWidget(row);

    connect(m_volumeSlider, &QSlider::valueChanged, this, [this](int value)
    {
        m_volume = value;
        m_volumeValueLabel->setText(QString::number(value));
    });
    connect(m_volumeSlider, &QSlider::sliderReleased, this, [this]() { applyVolume(); });
    return card;
}

/* 增益卡：说明文字 + MIC/AEC 两行滑条，松手才下发 (FB-292/293) */
QWidget *AudioPanel::buildGainCard(QWidget *parent)
{
    widgets::Card *card = new widgets::Card(QStringLiteral("card"), QStringLiteral("border_soft"),
                                            parent);
    card->setObjectName(QStringLiteral("gainCard"));
    QVBoxLayout *layout = new QVBoxLayout(card);
    layout->setContentsMargins(widgets::theme::SP_MD, widgets::theme::SP_MD,
                               widgets::theme::SP_MD, widgets::theme::SP_MD);
    layout->setSpacing(widgets::theme::SP_SM);
    layout->addWidget(
        widgets::sectionTitle(QStringLiteral("MIC / AEC 增益"), QStringLiteral("card"), card));

    QLabel *caption = new QLabel(QStringLiteral("0~19, 4 = 0dB"), card);
    caption->setObjectName(QStringLiteral("gainCaptionLabel"));
    caption->setFont(widgets::theme::uiFont(widgets::theme::FS_XS));
    caption->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("muted"))));
    layout->addWidget(caption);

    m_micSlider = buildSliderRow(card, QStringLiteral("MIC"), 3, 0, 19, m_mic, &m_micValueLabel);
    m_micSlider->setObjectName(QStringLiteral("micGainSlider"));
    m_micValueLabel->setObjectName(QStringLiteral("micGainValueLabel"));
    m_aecSlider = buildSliderRow(card, QStringLiteral("AEC"), 3, 0, 19, m_aec, &m_aecValueLabel);
    m_aecSlider->setObjectName(QStringLiteral("aecGainSlider"));
    m_aecValueLabel->setObjectName(QStringLiteral("aecGainValueLabel"));

    connect(m_micSlider, &QSlider::valueChanged, this, [this](int value)
    {
        m_mic = value;
        m_micValueLabel->setText(QString::number(value));
    });
    connect(m_aecSlider, &QSlider::valueChanged, this, [this](int value)
    {
        m_aec = value;
        m_aecValueLabel->setText(QString::number(value));
    });
    connect(m_micSlider, &QSlider::sliderReleased, this, [this]() { applyGain(); });
    connect(m_aecSlider, &QSlider::sliderReleased, this, [this]() { applyGain(); });
    return card;
}

/* 灵敏度卡：标题带 0x041E、两路 ±10.0 滑条、下发按钮与状态 (FB-294..298) */
QWidget *AudioPanel::buildSensitivityCard(QWidget *parent)
{
    widgets::Card *card = new widgets::Card(QStringLiteral("card"), QStringLiteral("border_soft"),
                                            parent);
    card->setObjectName(QStringLiteral("sensitivityCard"));
    QVBoxLayout *layout = new QVBoxLayout(card);
    layout->setContentsMargins(widgets::theme::SP_MD, widgets::theme::SP_MD,
                               widgets::theme::SP_MD, widgets::theme::SP_MD);
    layout->setSpacing(widgets::theme::SP_XS);
    layout->addWidget(widgets::sectionTitle(QStringLiteral("唤醒 / 命令词灵敏度 (0x041E)"),
                                            QStringLiteral("card"), card));

    QLabel *caption = new QLabel(QStringLiteral("偏移 ±10, 步进 0.1, 叠加在 US673 默认阈值上"), card);
    caption->setObjectName(QStringLiteral("sensitivityCaptionLabel"));
    caption->setFont(widgets::theme::uiFont(widgets::theme::FS_XS));
    caption->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("muted"))));
    layout->addWidget(caption);

    /* 滑条按 0.1 为单位，范围 -100~100，正好覆盖 ±10.0 (FB-295) */
    m_sensWakeupSlider = buildSliderRow(card, QStringLiteral("唤醒词"), 5, -100, 100, 0,
                                        &m_sensWakeupLabel);
    m_sensWakeupSlider->setObjectName(QStringLiteral("sensWakeupSlider"));
    m_sensWakeupLabel->setObjectName(QStringLiteral("sensWakeupValueLabel"));
    m_sensWakeupLabel->setText(QStringLiteral("0.0"));
    m_sensCmdSlider = buildSliderRow(card, QStringLiteral("命令词"), 5, -100, 100, 0,
                                     &m_sensCmdLabel);
    m_sensCmdSlider->setObjectName(QStringLiteral("sensCmdSlider"));
    m_sensCmdLabel->setObjectName(QStringLiteral("sensCmdValueLabel"));
    m_sensCmdLabel->setText(QStringLiteral("0.0"));

    QWidget *actions = new QWidget(card);
    QHBoxLayout *actionsLayout = new QHBoxLayout(actions);
    actionsLayout->setContentsMargins(0, widgets::theme::SP_SM, 0, 0);
    m_sensApplyButton = new widgets::RoundedButton(QStringLiteral("下发"),
                                                   widgets::RoundedButton::Primary, actions);
    m_sensApplyButton->setObjectName(QStringLiteral("sensApplyButton"));
    actionsLayout->addWidget(m_sensApplyButton);
    actionsLayout->addStretch(1);
    m_sensStateLabel = new QLabel(QStringLiteral("待下发"), actions);
    m_sensStateLabel->setObjectName(QStringLiteral("sensStateLabel"));
    m_sensStateLabel->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("muted"))));
    actionsLayout->addWidget(m_sensStateLabel);
    layout->addWidget(actions);

    m_sensActualLabel = new QLabel(QString(), card);
    m_sensActualLabel->setObjectName(QStringLiteral("sensActualLabel"));
    m_sensActualLabel->setFont(widgets::theme::uiFont(widgets::theme::FS_XS));
    m_sensActualLabel->setWordWrap(true);
    m_sensActualLabel->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("muted"))));
    layout->addWidget(m_sensActualLabel);

    connect(m_sensWakeupSlider, &QSlider::valueChanged, this, [this](int value)
    {
        m_sensWakeup = value / 10.0;
        m_sensWakeupLabel->setText(QString::number(m_sensWakeup, 'f', 1));
        m_sensStateLabel->setText(QStringLiteral("待下发"));
        refreshSensitivityActual();
    });
    connect(m_sensCmdSlider, &QSlider::valueChanged, this, [this](int value)
    {
        m_sensCmd = value / 10.0;
        m_sensCmdLabel->setText(QString::number(m_sensCmd, 'f', 1));
        m_sensStateLabel->setText(QStringLiteral("待下发"));
        refreshSensitivityActual();
    });
    connect(m_sensApplyButton, &QPushButton::clicked, this, [this]() { applySensitivity(); });
    return card;
}

/* 录音卡：热点/IP、模式单选、四个动作按钮、WAV 选择与播放行 (FB-300..313) */
QWidget *AudioPanel::buildRecordCard(QWidget *parent)
{
    widgets::Card *card = new widgets::Card(QStringLiteral("card"), QStringLiteral("border_soft"),
                                            parent);
    card->setObjectName(QStringLiteral("recordCard"));
    QVBoxLayout *layout = new QVBoxLayout(card);
    layout->setContentsMargins(widgets::theme::SP_MD, widgets::theme::SP_MD,
                               widgets::theme::SP_MD, widgets::theme::SP_MD);
    layout->setSpacing(widgets::theme::SP_XS);
    layout->addWidget(widgets::sectionTitle(QStringLiteral("局域网录音 / WAV 播放"),
                                            QStringLiteral("card"), card));

    QWidget *status = new QWidget(card);
    QHBoxLayout *statusLayout = new QHBoxLayout(status);
    statusLayout->setContentsMargins(0, 0, 0, 0);
    m_recordWifiLabel = new QLabel(QStringLiteral("test1 未连接"), status);
    m_recordWifiLabel->setObjectName(QStringLiteral("recordWifiLabel"));
    m_recordWifiLabel->setFont(widgets::theme::uiFont(widgets::theme::FS_SM));
    m_recordWifiLabel->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("muted"))));
    statusLayout->addWidget(m_recordWifiLabel, 1);
    QLabel *ipCaption = new QLabel(QStringLiteral("设备 IP"), status);
    ipCaption->setFont(widgets::theme::uiFont(widgets::theme::FS_XS));
    ipCaption->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("muted"))));
    statusLayout->addWidget(ipCaption);
    m_recordIpLabel = new QLabel(QStringLiteral("--"), status);
    m_recordIpLabel->setObjectName(QStringLiteral("recordIpLabel"));
    m_recordIpLabel->setFont(widgets::theme::monoFont(widgets::theme::FS_SM));
    statusLayout->addWidget(m_recordIpLabel);
    layout->addWidget(status);

    layout->addWidget(buildRecordModeRow(card));
    layout->addWidget(buildRecordActionRow(card));
    layout->addWidget(buildPlayRow(card));
    return card;
}

/* 录音模式行：两个模式单选，录音期间由 record 事件统一禁用 (FB-302) */
QWidget *AudioPanel::buildRecordModeRow(QWidget *parent)
{
    QWidget *row = new QWidget(parent);
    row->setObjectName(QStringLiteral("recordModeRow"));
    QHBoxLayout *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(widgets::theme::SP_MD);
    QLabel *caption = new QLabel(QStringLiteral("录音模式"), row);
    caption->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("muted"))));
    layout->addWidget(caption);
    m_mode1Button = new QRadioButton(QStringLiteral("模式1  MIC_RAW + AEC_REF"), row);
    m_mode1Button->setObjectName(QStringLiteral("recordMode1Button"));
    m_mode1Button->setChecked(true);
    m_mode2Button = new QRadioButton(QStringLiteral("模式2  MIC_RAW + AEC_OUT"), row);
    m_mode2Button->setObjectName(QStringLiteral("recordMode2Button"));
    layout->addWidget(m_mode1Button);
    layout->addWidget(m_mode2Button);
    layout->addStretch(1);
    return row;
}

/* 录音动作行：进入/开始/停止/退出 + 录音状态文字 (FB-303..307) */
QWidget *AudioPanel::buildRecordActionRow(QWidget *parent)
{
    QWidget *row = new QWidget(parent);
    row->setObjectName(QStringLiteral("recordActionRow"));
    QHBoxLayout *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(widgets::theme::SP_XS);
    m_recordEnterButton = new widgets::RoundedButton(QStringLiteral("进入"),
                                                     widgets::RoundedButton::Ghost, row);
    m_recordEnterButton->setObjectName(QStringLiteral("recordEnterButton"));
    m_recordStartButton = new widgets::RoundedButton(QStringLiteral("开始"),
                                                     widgets::RoundedButton::Primary, row);
    m_recordStartButton->setObjectName(QStringLiteral("recordStartButton"));
    m_recordStopButton = new widgets::RoundedButton(QStringLiteral("停止"),
                                                    widgets::RoundedButton::Danger, row);
    m_recordStopButton->setObjectName(QStringLiteral("recordStopButton"));
    m_recordExitButton = new widgets::RoundedButton(QStringLiteral("退出"),
                                                    widgets::RoundedButton::Subtle, row);
    m_recordExitButton->setObjectName(QStringLiteral("recordExitButton"));
    layout->addWidget(m_recordEnterButton);
    layout->addWidget(m_recordStartButton);
    layout->addWidget(m_recordStopButton);
    layout->addWidget(m_recordExitButton);
    m_recordStateLabel = new QLabel(QStringLiteral("空闲"), row);
    m_recordStateLabel->setObjectName(QStringLiteral("recordStateLabel"));
    m_recordStateLabel->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("accent"))));
    layout->addWidget(m_recordStateLabel, 1);

    connect(m_recordEnterButton, &QPushButton::clicked, this, [this]() { enterRecording(); });
    connect(m_recordStartButton, &QPushButton::clicked, this, [this]() { startRecording(); });
    connect(m_recordStopButton, &QPushButton::clicked, this, [this]() { stopRecording(); });
    connect(m_recordExitButton, &QPushButton::clicked, this, [this]() { exitRecording(); });
    return row;
}

/* 播放行：选择 WAV、文件信息、循环开关、播放/停止 (FB-308..313) */
QWidget *AudioPanel::buildPlayRow(QWidget *parent)
{
    QWidget *row = new QWidget(parent);
    row->setObjectName(QStringLiteral("playRow"));
    QHBoxLayout *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(widgets::theme::SP_XS);
    QPushButton *choose = new widgets::RoundedButton(QStringLiteral("选择单声道 WAV"),
                                                     widgets::RoundedButton::Subtle, row);
    choose->setObjectName(QStringLiteral("recordChooseWavButton"));
    layout->addWidget(choose);
    m_playFileLabel = new QLabel(QStringLiteral("未选择 WAV（16bit/单声道，自动转16kHz）"), row);
    m_playFileLabel->setObjectName(QStringLiteral("playFileLabel"));
    m_playFileLabel->setFont(widgets::theme::uiFont(widgets::theme::FS_XS));
    m_playFileLabel->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("muted"))));
    layout->addWidget(m_playFileLabel, 1);
    widgets::Chip *loopChip = widgets::toggleChip(QStringLiteral("循环"), false,
                                                  [this](bool active) { m_playLoop = active; }, row);
    loopChip->setObjectName(QStringLiteral("playLoopChip"));
    layout->addWidget(loopChip);
    QPushButton *play = new widgets::RoundedButton(QStringLiteral("播放"),
                                                   widgets::RoundedButton::Primary, row);
    play->setObjectName(QStringLiteral("recordPlayButton"));
    layout->addWidget(play);
    QPushButton *stop = new widgets::RoundedButton(QStringLiteral("停止"),
                                                   widgets::RoundedButton::Ghost, row);
    stop->setObjectName(QStringLiteral("recordStopPlayButton"));
    layout->addWidget(stop);

    connect(choose, &QPushButton::clicked, this, [this]() { chooseWav(); });
    connect(play, &QPushButton::clicked, this, [this]() { playWav(); });
    connect(stop, &QPushButton::clicked, this, [this]() { stopPlayback(); });
    return row;
}

/* 曲线卡：类型下拉 + 下发按钮 + 三套参数区 (FB-314..319) */
QWidget *AudioPanel::buildCurveCard(QWidget *parent)
{
    widgets::Card *card = new widgets::Card(QStringLiteral("card"), QStringLiteral("border_soft"),
                                            parent);
    card->setObjectName(QStringLiteral("curveCard"));
    QVBoxLayout *layout = new QVBoxLayout(card);
    layout->setContentsMargins(widgets::theme::SP_MD, widgets::theme::SP_MD,
                               widgets::theme::SP_MD, widgets::theme::SP_MD);
    layout->setSpacing(widgets::theme::SP_SM);
    layout->addWidget(
        widgets::sectionTitle(QStringLiteral("音量曲线 (0x0204)"), QStringLiteral("card"), card));

    QWidget *top = new QWidget(card);
    QHBoxLayout *topLayout = new QHBoxLayout(top);
    topLayout->setContentsMargins(0, 0, 0, 0);
    topLayout->setSpacing(widgets::theme::SP_XS);
    QLabel *caption = new QLabel(QStringLiteral("曲线类型"), top);
    caption->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("muted"))));
    topLayout->addWidget(caption);
    m_curveTypeCombo = new QComboBox(top);
    m_curveTypeCombo->setObjectName(QStringLiteral("curveTypeCombo"));
    m_curveTypeCombo->addItems({QStringLiteral("默认曲线"), QStringLiteral("对数曲线"),
                                QStringLiteral("自定义曲线")});
    m_curveTypeCombo->setFixedWidth(
        QFontMetrics(m_curveTypeCombo->font()).horizontalAdvance(QStringLiteral("自定义曲线")) + 48);
    topLayout->addWidget(m_curveTypeCombo);
    QPushButton *apply = new widgets::RoundedButton(QStringLiteral("下发曲线"),
                                                    widgets::RoundedButton::Primary, top);
    apply->setObjectName(QStringLiteral("curveApplyButton"));
    topLayout->addWidget(apply);
    topLayout->addStretch(1);
    m_curveStateLabel = new QLabel(QStringLiteral("待下发"), top);
    m_curveStateLabel->setObjectName(QStringLiteral("curveStateLabel"));
    m_curveStateLabel->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("muted"))));
    topLayout->addWidget(m_curveStateLabel);
    layout->addWidget(top);

    QWidget *params = new QWidget(card);
    QVBoxLayout *paramsLayout = new QVBoxLayout(params);
    paramsLayout->setContentsMargins(0, 0, 0, 0);
    paramsLayout->setSpacing(widgets::theme::SP_XS);
    m_curveDefaultBox = buildCurveDefaultBox(params);
    m_curveLogBox = buildCurveLogBox(params);
    m_curveCustomBox = buildCurveCustomBox(params);
    paramsLayout->addWidget(m_curveDefaultBox);
    paramsLayout->addWidget(m_curveLogBox);
    paramsLayout->addWidget(m_curveCustomBox);
    layout->addWidget(params);

    connect(m_curveTypeCombo, &QComboBox::currentIndexChanged, this,
            [this](int) { showCurveParams(); });
    connect(apply, &QPushButton::clicked, this, [this]() { applyCurve(); });
    showCurveParams();
    return card;
}

/* 默认曲线说明区：没有参数输入 (FB-318) */
QWidget *AudioPanel::buildCurveDefaultBox(QWidget *parent)
{
    QWidget *box = new QWidget(parent);
    box->setObjectName(QStringLiteral("curveDefaultBox"));
    QHBoxLayout *layout = new QHBoxLayout(box);
    layout->setContentsMargins(0, 0, 0, 0);
    QLabel *label = new QLabel(
        QStringLiteral("使用模组内置默认音量表，下发后清除模组中保存的曲线"), box);
    label->setObjectName(QStringLiteral("curveDefaultLabel"));
    label->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("muted"))));
    layout->addWidget(label);
    return box;
}

/* 对数曲线参数区：最大dB、最小dB、系数K (FB-316) */
QWidget *AudioPanel::buildCurveLogBox(QWidget *parent)
{
    QWidget *box = new QWidget(parent);
    box->setObjectName(QStringLiteral("curveLogBox"));
    QHBoxLayout *layout = new QHBoxLayout(box);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(widgets::theme::SP_SM);
    /* 参数名用与源码一致的宽 6 字符（中文按两字符宽） */
    const QStringList names = {QStringLiteral("最大dB"), QStringLiteral("最小dB"),
                               QStringLiteral("系数K")};
    QLineEdit **targets[3] = {&m_curveLogMaxEdit, &m_curveLogMinEdit, &m_curveLogKEdit};
    for (int index = 0; index < 3; ++index)
    {
        QWidget *cell = buildCurveParamCell(box, names.at(index), 6);
        *targets[index] = widgets::entry(cell);
        (*targets[index])->setText(
            QString::number(kCurveLogDefault[index] / 100.0, 'f', 2));
        cell->layout()->addWidget(*targets[index]);
        layout->addWidget(cell, 1);
    }
    m_curveLogMaxEdit->setObjectName(QStringLiteral("curveLogMaxEdit"));
    m_curveLogMinEdit->setObjectName(QStringLiteral("curveLogMinEdit"));
    m_curveLogKEdit->setObjectName(QStringLiteral("curveLogKEdit"));
    return box;
}

/* 自定义曲线参数区：11 个采样点按 4 列排布 (FB-317) */
QWidget *AudioPanel::buildCurveCustomBox(QWidget *parent)
{
    QWidget *box = new QWidget(parent);
    box->setObjectName(QStringLiteral("curveCustomBox"));
    QGridLayout *layout = new QGridLayout(box);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(widgets::theme::SP_XS);
    for (int index = 0; index < 11; ++index)
    {
        const QString name = QStringLiteral("v%1").arg(kCurvePointVols[index]);
        QWidget *cell = buildCurveParamCell(box, name, 5);
        QLineEdit *edit = widgets::entry(cell);
        edit->setObjectName(QStringLiteral("curveCustomEdit%1").arg(index));
        edit->setText(QString::number(kCurvePointsDefault[index] / 100.0, 'f', 2));
        cell->layout()->addWidget(edit);
        layout->addWidget(cell, index / 4, index % 4);
        m_curveCustomEdits.append(edit);
    }
    return box;
}

/* 造一个「参数名 + 输入框」单元格，参数名按固定字符宽对齐 (serial_page.py:1235-1261) */
QWidget *AudioPanel::buildCurveParamCell(QWidget *parent, const QString &name, int nameWidth)
{
    QWidget *cell = new QWidget(parent);
    QHBoxLayout *layout = new QHBoxLayout(cell);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(widgets::theme::SP_XS);
    QLabel *label = new QLabel(name, cell);
    label->setFont(widgets::theme::uiFont(widgets::theme::FS_XS));
    label->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("muted"))));
    label->setFixedWidth(QFontMetrics(label->font()).horizontalAdvance(QStringLiteral("中")) * nameWidth);
    layout->addWidget(label);
    return cell;
}

/* 造下半区：左曲线预览、右设备回包 (serial_page.py:791-794) */
QWidget *AudioPanel::buildDisplayArea()
{
    m_displaySplitter = new QSplitter(Qt::Horizontal, this);
    m_displaySplitter->setObjectName(QStringLiteral("audioDisplaySplitter"));
    m_displaySplitter->addWidget(buildCurvePreviewCard(m_displaySplitter));
    m_displaySplitter->addWidget(buildReplyCard(m_displaySplitter));
    /* 源码左右占比 0.52，两边最小 300 像素 */
    m_displaySplitter->setStretchFactor(0, 52);
    m_displaySplitter->setStretchFactor(1, 48);
    m_displaySplitter->setSizes({520, 480});
    m_displaySplitter->setChildrenCollapsible(false);
    return m_displaySplitter;
}

/* 曲线预览卡：标题 + 坐标轴说明 + 画布 (serial_page.py:796-816) */
QWidget *AudioPanel::buildCurvePreviewCard(QWidget *parent)
{
    widgets::Card *card = new widgets::Card(QStringLiteral("card"), QStringLiteral("border_soft"),
                                            parent);
    card->setObjectName(QStringLiteral("curvePreviewCard"));
    QVBoxLayout *layout = new QVBoxLayout(card);
    layout->setContentsMargins(widgets::theme::SP_MD, widgets::theme::SP_MD,
                               widgets::theme::SP_MD, widgets::theme::SP_MD);
    layout->setSpacing(widgets::theme::SP_XS);
    QWidget *head = new QWidget(card);
    QHBoxLayout *headLayout = new QHBoxLayout(head);
    headLayout->setContentsMargins(0, 0, 0, 0);
    QLabel *title = new QLabel(QStringLiteral("音量曲线预览"), head);
    title->setObjectName(QStringLiteral("curvePreviewTitle"));
    title->setFont(widgets::theme::uiFont(widgets::theme::FS_MD, true));
    headLayout->addWidget(title);
    headLayout->addStretch(1);
    QLabel *caption = new QLabel(QStringLiteral("横轴音量 0~100 · 纵轴 dB"), head);
    caption->setFont(widgets::theme::uiFont(widgets::theme::FS_XS));
    caption->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("faint"))));
    headLayout->addWidget(caption);
    layout->addWidget(head);
    m_curveCanvas = new CurveCanvas(card);
    m_curveCanvas->setObjectName(QStringLiteral("curveCanvas"));
    layout->addWidget(m_curveCanvas, 1);
    return card;
}

/* 设备回包卡：标题 + 刷新 + 三项只读状态 + 五项录音指标 (serial_page.py:1447-1519) */
QWidget *AudioPanel::buildReplyCard(QWidget *parent)
{
    widgets::Card *card = new widgets::Card(QStringLiteral("card"), QStringLiteral("border_soft"),
                                            parent);
    card->setObjectName(QStringLiteral("replyCard"));
    QVBoxLayout *layout = new QVBoxLayout(card);
    layout->setContentsMargins(widgets::theme::SP_MD, widgets::theme::SP_MD,
                               widgets::theme::SP_MD, widgets::theme::SP_MD);
    layout->setSpacing(widgets::theme::SP_XS);

    QWidget *head = new QWidget(card);
    QHBoxLayout *headLayout = new QHBoxLayout(head);
    headLayout->setContentsMargins(0, 0, 0, 0);
    QLabel *title = new QLabel(QStringLiteral("设备回包"), head);
    title->setObjectName(QStringLiteral("replyTitle"));
    title->setFont(widgets::theme::uiFont(widgets::theme::FS_MD, true));
    headLayout->addWidget(title);
    headLayout->addStretch(1);
    QPushButton *refresh = new widgets::RoundedButton(QStringLiteral("刷新"),
                                                      widgets::RoundedButton::Subtle, head);
    refresh->setObjectName(QStringLiteral("audioRefreshButton"));
    headLayout->addWidget(refresh);
    layout->addWidget(head);

    widgets::ScrollFrame *scroller = new widgets::ScrollFrame(card);
    scroller->setObjectName(QStringLiteral("replyScroll"));
    QWidget *body = scroller->body();
    QVBoxLayout *bodyLayout = new QVBoxLayout(body);
    bodyLayout->setContentsMargins(0, 0, 0, 0);
    bodyLayout->setSpacing(widgets::theme::SP_XS);

    m_stVolumeLabel = nullptr;
    QLabel *micLabel = nullptr;
    QLabel *aecLabel = nullptr;
    bodyLayout->addWidget(buildStatusRow(body, QStringLiteral("音量"), 8,
                                         QStringLiteral("stVolumeLabel"), &m_stVolumeLabel));
    bodyLayout->addWidget(buildStatusRow(body, QStringLiteral("MIC 增益"), 8,
                                         QStringLiteral("stMicLabel"), &micLabel));
    bodyLayout->addWidget(buildStatusRow(body, QStringLiteral("AEC 增益"), 8,
                                         QStringLiteral("stAecLabel"), &aecLabel));
    m_stMicLabel = micLabel;
    m_stAecLabel = aecLabel;
    bodyLayout->addWidget(widgets::separator(Qt::Horizontal, body));
    bodyLayout->addWidget(widgets::sectionTitle(QStringLiteral("录音指标"), QStringLiteral("card"),
                                                body));

    m_connValue = buildReadonlyValue(body, QStringLiteral("recordConnectionText"), 1);
    m_fileValue = buildReadonlyValue(body, QStringLiteral("recordFileText"), 2);
    m_metricsValue = buildReadonlyValue(body, QStringLiteral("recordMetricsText"), 3);
    m_playValue = buildReadonlyValue(body, QStringLiteral("playStateText"), 1);
    m_deviceValue = buildReadonlyValue(body, QStringLiteral("deviceStateText"), 3);
    m_connValue->setPlainText(QStringLiteral("未连接"));
    m_fileValue->setPlainText(QStringLiteral("--"));
    m_metricsValue->setPlainText(QStringLiteral("帧 0 · PCM 0 B · 序号缺失 0 · 不完整 0"));
    m_playValue->setPlainText(QStringLiteral("未播放"));
    m_deviceValue->setPlainText(QStringLiteral("等待设备状态"));
    appendMetricRows(body, QStringLiteral("连接"), m_connValue);
    appendMetricRows(body, QStringLiteral("文件"), m_fileValue);
    appendMetricRows(body, QStringLiteral("采集"), m_metricsValue);
    appendMetricRows(body, QStringLiteral("播放"), m_playValue);
    appendMetricRows(body, QStringLiteral("设备"), m_deviceValue);
    bodyLayout->addStretch(1);
    layout->addWidget(scroller, 1);

    connect(refresh, &QPushButton::clicked, this, [this]() { queryDeviceState(); });
    return card;
}

/* 造一行「名称 + 只读单行状态」，名称列宽固定 (FB-327) */
QWidget *AudioPanel::buildStatusRow(QWidget *parent, const QString &name, int nameWidth,
                                    const QString &objectName, QLabel **valueOut)
{
    QWidget *row = new QWidget(parent);
    row->setObjectName(objectName + QStringLiteral("Row"));
    QHBoxLayout *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(widgets::theme::SP_XS);
    QLabel *caption = new QLabel(name, row);
    caption->setFont(widgets::theme::uiFont(widgets::theme::FS_SM));
    caption->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("muted"))));
    caption->setFixedWidth(
        QFontMetrics(caption->font()).horizontalAdvance(QStringLiteral("中")) * nameWidth);
    layout->addWidget(caption);
    QLabel *value = new QLabel(QStringLiteral("--"), row);
    value->setObjectName(objectName);
    value->setFont(widgets::theme::monoFont(widgets::theme::FS_SM));
    value->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    value->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("text"))));
    layout->addWidget(value, 1);
    *valueOut = value;
    return row;
}

/* 把一项只读指标接到行里：名称列宽 5，与源码一致 (FB-328) */
void AudioPanel::appendMetricRows(QWidget *parent, const QString &name, QPlainTextEdit *value)
{
    QWidget *row = new QWidget(parent);
    QHBoxLayout *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(widgets::theme::SP_XS);
    QLabel *caption = new QLabel(name, row);
    caption->setFont(widgets::theme::uiFont(widgets::theme::FS_SM));
    caption->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("muted"))));
    caption->setFixedWidth(
        QFontMetrics(caption->font()).horizontalAdvance(QStringLiteral("中")) * 5);
    caption->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    layout->addWidget(caption);
    layout->addWidget(value, 1);
    parent->layout()->addWidget(row);
}

/* 只读状态文本：可选可复制、只读、xterm 光标、按词换行 (FB-326) */
QPlainTextEdit *AudioPanel::buildReadonlyValue(QWidget *parent, const QString &name, int lines)
{
    QPlainTextEdit *edit = new QPlainTextEdit(parent);
    edit->setObjectName(name);
    edit->setReadOnly(true);
    edit->setFrameShape(QFrame::NoFrame);
    edit->setCursor(Qt::IBeamCursor);
    edit->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    edit->setFont(widgets::theme::monoFont(widgets::theme::FS_SM));
    edit->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    edit->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    edit->document()->setDocumentMargin(2);
    const int lineHeight = QFontMetrics(edit->font()).lineSpacing();
    edit->setFixedHeight(lines * lineHeight + 6);
    edit->setStyleSheet(
        QStringLiteral("QPlainTextEdit { background-color: %1; color: %2; border: none; }")
            .arg(widgets::theme::getColor(QStringLiteral("card")),
                 widgets::theme::getColor(QStringLiteral("text"))));
    return edit;
}

/* 造一行「名称 + 数值 + 滑条」；数值文本由调用方按需刷新 (FB-293/295) */
QSlider *AudioPanel::buildSliderRow(QWidget *parent, const QString &name, int valueWidth,
                                    int minimum, int maximum, int value, QLabel **valueLabel)
{
    QWidget *row = new QWidget(parent);
    QHBoxLayout *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(widgets::theme::SP_SM);
    QLabel *nameLabel = new QLabel(name, row);
    nameLabel->setFont(widgets::theme::uiFont(widgets::theme::FS_SM, true));
    nameLabel->setFixedWidth(
        QFontMetrics(nameLabel->font()).horizontalAdvance(QStringLiteral("中")) * 4);
    layout->addWidget(nameLabel);
    QLabel *valueLabelWidget = new QLabel(QString::number(value), row);
    valueLabelWidget->setFont(widgets::theme::monoFont(widgets::theme::FS_BASE, true));
    valueLabelWidget->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;")
            .arg(widgets::theme::getColor(QStringLiteral("accent"))));
    valueLabelWidget->setFixedWidth(
        QFontMetrics(valueLabelWidget->font()).horizontalAdvance(QStringLiteral("0")) * valueWidth
        + 4);
    layout->addWidget(valueLabelWidget);
    QSlider *slider = new QSlider(Qt::Horizontal, row);
    slider->setRange(minimum, maximum);
    slider->setValue(value);
    layout->addWidget(slider, 1);
    parent->layout()->addWidget(row);
    *valueLabel = valueLabelWidget;
    return slider;
}

}
