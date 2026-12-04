#include "pages/serial/ConnectionBar.h"

#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMainWindow>
#include <QPushButton>
#include <QSerialPortInfo>
#include <QStatusBar>

#include "pages/serial/SerialBus.h"
#include "transport/serial_session.h"

/*
 * 连接控制条：端口/波特率下拉、刷新、连接/断开、连接时复位与三态状态标签。
 * 数据流向（箭头向右表示调用/数据方向）：
 *   点连接 ─► connectMonitor ─► SerialBus::startMonitor ─► 串口线程
 *   SerialBus::stateChanged/connected ─► refreshControls ─► 按钮文案 + 状态标签 + 主窗口状态栏
 * 基线：FB-001..FB-016。
 */
namespace pages
{
namespace
{
/* Espressif 官方 VID，用来锁定原生 USB-Serial/JTAG 口 (serial_page.py:45)。 */
constexpr quint16 kEsp32VendorId = 0x303A;
/* 波特率候选五项与默认值 (serial_page.py:46、2173-2175)。 */
const QStringList kBaudChoices = {
    QStringLiteral("115200"), QStringLiteral("74880"), QStringLiteral("230400"),
    QStringLiteral("460800"), QStringLiteral("921600"),
};
const QString kDefaultBaud = QStringLiteral("115200");
/* 未选端口提示 (serial_page.py:2523)。 */
QString noPortText()
{
    return QStringLiteral("!! 未选择端口");
}
}

/*
 * 本机串口设备名。参数：无。返回：按系统枚举顺序排列的设备名（如 COM3）。
 */
QStringList listSerialPorts()
{
    QStringList names;
    const QList<QSerialPortInfo> ports = QSerialPortInfo::availablePorts();
    for (const QSerialPortInfo &port : ports)
    {
        names.append(port.portName());
    }
    return names;
}

/*
 * 探测 ESP32 原生口。参数：无。返回：第一个 VID 为 0x303A 的设备名，找不到返回空串。
 */
QString detectEsp32Port()
{
    const QList<QSerialPortInfo> ports = QSerialPortInfo::availablePorts();
    for (const QSerialPortInfo &port : ports)
    {
        /* 业务条件：只有带 VID 且正好是 Espressif 的端口才算原生口，其它桥接芯片不算。 */
        if (port.hasVendorIdentifier() && port.vendorIdentifier() == kEsp32VendorId)
        {
            return port.portName();
        }
    }
    return QString();
}

/*
 * 构造控制条。参数：bus 串口总线，parent 父控件。返回：无。
 */
ConnectionBar::ConnectionBar(SerialBus *bus, QWidget *parent)
    : QWidget(parent)
    , m_bus(bus)
{
    setObjectName(QStringLiteral("connectionBar"));

    QHBoxLayout *layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    QLabel *portCaption = new QLabel(QStringLiteral("端口"), this);
    portCaption->setObjectName(QStringLiteral("connectionCaption"));
    layout->addWidget(portCaption);

    m_portBox = new QComboBox(this);
    m_portBox->setObjectName(QStringLiteral("portComboBox"));
    /* 不可编辑＝只读下拉，只能选不能手输 (serial_page.py:2167 state="readonly")。 */
    m_portBox->setEditable(false);
    m_portBox->setMinimumWidth(90);
    layout->addWidget(m_portBox);

    QPushButton *refreshButton = new QPushButton(QStringLiteral("刷新"), this);
    refreshButton->setObjectName(QStringLiteral("refreshPortsButton"));
    layout->addWidget(refreshButton);

    QLabel *baudCaption = new QLabel(QStringLiteral("波特率"), this);
    baudCaption->setObjectName(QStringLiteral("connectionCaption"));
    layout->addWidget(baudCaption);

    m_baudBox = new QComboBox(this);
    m_baudBox->setObjectName(QStringLiteral("baudComboBox"));
    /* 可编辑＝除候选项外允许手输自定义波特率 (serial_page.py:2173-2176)。 */
    m_baudBox->setEditable(true);
    m_baudBox->addItems(kBaudChoices);
    m_baudBox->setCurrentText(kDefaultBaud);
    /* 宽度按 Python 的 width=8 给足，否则「115200」会被裁成「15200」。 */
    m_baudBox->setMinimumWidth(100);
    layout->addWidget(m_baudBox);

    m_connectButton = new QPushButton(QStringLiteral("连接"), this);
    m_connectButton->setObjectName(QStringLiteral("connectButton"));
    layout->addWidget(m_connectButton);

    m_resetCheck = new QCheckBox(QStringLiteral("连接时复位"), this);
    m_resetCheck->setObjectName(QStringLiteral("resetOnConnectCheck"));
    m_resetCheck->setChecked(false);   /* 默认连接不复位 (serial_page.py:584) */
    layout->addWidget(m_resetCheck);
    layout->addStretch(1);

    m_statusLabel = new QLabel(this);
    m_statusLabel->setObjectName(QStringLiteral("connectionStatusLabel"));
    layout->addWidget(m_statusLabel);

    connect(refreshButton, &QPushButton::clicked, this, [this]()
    {
        refreshPorts(true);
    });
    connect(m_connectButton, &QPushButton::clicked, this, [this]()
    {
        /* 业务条件：已经在监视（含掉线等待）时这个按钮含义是「断开」，否则是「连接」。 */
        if (m_bus->isMonitoring())
        {
            disconnectMonitor();
            return;
        }
        connectMonitor();
    });
    connect(bus, &SerialBus::stateChanged, this, [this](transport::SerialState)
    {
        refreshControls();
    });
    connect(bus, &SerialBus::connected, this, [this](const QString &, int)
    {
        refreshControls();
    });

    /* 页面初始化先刷新一次并自动选中 ESP32 口 (serial_page.py:611)。 */
    refreshPorts(true);
    refreshControls();
}

/*
 * 当前端口名。参数：无。返回：下拉框里选中的端口，空表示没选。
 */
QString ConnectionBar::selectedPort() const
{
    return m_portBox->currentText().trimmed();
}

/*
 * 起监视。参数：无。返回：无；未选端口时只提示不启动。
 */
void ConnectionBar::connectMonitor()
{
    const QString port = selectedPort();
    /* 业务条件：端口为空不许连接，也不启动读取线程 (serial_page.py:2521-2525)。 */
    if (port.isEmpty())
    {
        showStatus(noPortText());
        return;
    }
    if (!m_bus->startMonitor(port, m_baudBox->currentText(), m_resetCheck->isChecked()))
    {
        showStatus(noPortText());
        return;
    }
    refreshControls();
}

/*
 * 停监视。参数：无。返回：无。
 */
void ConnectionBar::disconnectMonitor()
{
    m_bus->stopMonitor();
    refreshControls();
}

/*
 * 置灰连接按钮。参数：enabled 为假表示编译/烧录期间不许点。返回：无。
 */
void ConnectionBar::setConnectEnabled(bool enabled)
{
    m_connectButton->setEnabled(enabled);
}

/*
 * 刷新端口列表。参数：selectEsp32 是否优先自动选中 ESP32 口。返回：无。
 */
void ConnectionBar::refreshPorts(bool selectEsp32)
{
    const QStringList ports = listSerialPorts();
    m_portBox->clear();
    m_portBox->addItems(ports);
    /* 业务条件：要求自动识别且探测到的 ESP32 口在列表里，直接选中它 (serial_page.py:2505-2509)。 */
    if (selectEsp32)
    {
        const QString espPort = detectEsp32Port();
        if (!espPort.isEmpty() && ports.contains(espPort))
        {
            m_portBox->setCurrentText(espPort);
            return;
        }
    }
    /* 业务条件：没自动选中时，列表非空且当前没选就默认选第一个 (serial_page.py:2510-2511)。 */
    if (!ports.isEmpty() && m_portBox->currentText().isEmpty())
    {
        m_portBox->setCurrentText(ports.first());
    }
}

/*
 * 刷新按钮文字与状态标签。参数：无。返回：无。
 */
void ConnectionBar::refreshControls()
{
    const bool monitoring = m_bus->isMonitoring();
    m_connectButton->setText(monitoring ? QStringLiteral("断开") : QStringLiteral("连接"));
    /* 三态文案逐字对齐 Python _update_status (serial_page.py:3022-3027)。 */
    if (!monitoring)
    {
        showStatus(QStringLiteral("未连接"));
        return;
    }
    if (m_bus->isOpen())
    {
        showStatus(QStringLiteral("● 已连接 %1@%2").arg(m_bus->portName()).arg(m_bus->baudRate()));
        return;
    }
    showStatus(QStringLiteral("◐ 等待 %1 重连…").arg(m_bus->portName()));
}

/*
 * 写状态。参数：text 要显示的文案。返回：无；主窗口有状态栏时同写一份。
 */
void ConnectionBar::showStatus(const QString &text)
{
    m_statusLabel->setText(text);
    QMainWindow *mainWindow = qobject_cast<QMainWindow *>(window());
    /* 业务条件：本控件被放进主窗口才写全局状态栏，单测里没有主窗口就只写本地标签。 */
    if (mainWindow != nullptr && mainWindow->statusBar() != nullptr)
    {
        mainWindow->statusBar()->showMessage(text);
    }
}
}
