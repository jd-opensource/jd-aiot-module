#pragma once

#include <QWidget>

namespace pages
{
class SerialBus;

/*
 * 产测页：产测配置（ssid/密码/超时等）读写、开始产测、逐项结果显示与手工确认。
 * 功能依据：serial_page.py:4019-4045（配置读写）、4747-5188（_build_factory_page 到产测流程）。
 * 基线：FB-204..FB-253。
 */
class FactoryPanel : public QWidget
{
    Q_OBJECT

public:
    /* 构造产测页。参数说明：bus 是串口总线（不接管所有权），parent 是父控件。 */
    explicit FactoryPanel(SerialBus *bus, QWidget *parent = nullptr);
};
}
