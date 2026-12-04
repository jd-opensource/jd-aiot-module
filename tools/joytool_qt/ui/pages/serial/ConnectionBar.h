#pragma once

#include <QWidget>

namespace pages
{
class SerialBus;

/*
 * 连接控制条：端口下拉、刷新、波特率、「连接/断开」、「连接时复位」开关与连接状态标签。
 * 功能依据：serial_page.py:2167-2185（控制区）、2502-2610（刷新与开关口）、3011-3040（状态文案）。
 * 基线：FB-001..FB-021。
 */
class ConnectionBar : public QWidget
{
    Q_OBJECT

public:
    /* 构造控制条。参数说明：bus 是串口总线（不接管所有权），parent 是父控件。 */
    explicit ConnectionBar(SerialBus *bus, QWidget *parent = nullptr);
};
}
