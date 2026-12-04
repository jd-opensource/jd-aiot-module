#pragma once

#include <QString>
#include <QStringList>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;

namespace pages
{
class SerialBus;

/* 本机串口设备名，顺序即系统枚举顺序 (serial_page.py:312-313)。 */
QStringList listSerialPorts();
/* 第一个 VID 为 0x303A 的串口设备名，没有返回空串 (serial_page.py:304-309)。 */
QString detectEsp32Port();

/*
 * 连接控制条：端口下拉、刷新、波特率、「连接/断开」、「连接时复位」开关与连接状态标签。
 * 功能依据：serial_page.py:2167-2185（控制区）、2502-2611（刷新与开串口）、3011-3040（状态文案）。
 * 线程：只在界面线程用；串口打开与重连由 SerialBus 在工作线程里做。
 * 数据流向（箭头向右表示调用/数据方向）：
 *   用户点连接 ─► SerialBus::startMonitor ─► 串口线程开端口
 *   SerialBus::stateChanged/connected ─► refreshControls ─► 按钮文案与右侧状态标签
 * 基线：FB-001..FB-016。
 */
class ConnectionBar : public QWidget
{
    Q_OBJECT

public:
    /* 构造控制条。参数说明：bus 是串口总线（不接管所有权），parent 是父控件。 */
    explicit ConnectionBar(SerialBus *bus, QWidget *parent = nullptr);

    /* 下拉框当前端口名，空表示没选（烧录流程取它当 -p 参数）。 */
    QString selectedPort() const;
    /* 起监视：点「连接」与烧录结束自动重连共用。返回：无。 */
    void connectMonitor();
    /* 停监视：点「断开」与烧录前释放端口共用。返回：无。 */
    void disconnectMonitor();
    /* 编译/烧录期间禁止再点「连接」(serial_page.py:3127)。参数说明：enabled 为假表示置灰。 */
    void setConnectEnabled(bool enabled);

private:
    /* 重新枚举系统串口。参数说明：selectEsp32 为真时优先自动选中 ESP32 口 (serial_page.py:2502-2511)。 */
    void refreshPorts(bool selectEsp32);
    /* 按总线状态刷新按钮文字与右侧状态标签 (serial_page.py:2537、2554、3022-3027)。 */
    void refreshControls();
    /* 写状态标签，并在有主窗口状态栏时同写一份（对齐 Python 的 app.set_status）。 */
    void showStatus(const QString &text);

    SerialBus *m_bus = nullptr;             /* 串口总线，不接管所有权 */
    QComboBox *m_portBox = nullptr;         /* 端口下拉，只读（不可手输） */
    QComboBox *m_baudBox = nullptr;         /* 波特率下拉，可手输 */
    QPushButton *m_connectButton = nullptr; /* 连接/断开一键切换 */
    QCheckBox *m_resetCheck = nullptr;      /* 「连接时复位」开关 */
    QLabel *m_statusLabel = nullptr;        /* 右侧三态状态标签 */
};
}
