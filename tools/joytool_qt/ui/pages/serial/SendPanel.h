#pragma once

#include <QWidget>

namespace joytool
{
class CommandTable;
}

namespace pages
{
class SerialBus;

/*
 * 发送面板：发送输入框、HEX 选项、追加回车、单次发送、循环发送与「停止循环」、快捷按钮。
 * 功能依据：serial_page.py:3254-3300（_log_tx/_parse_tx/_tx）、3293-3410（_build_send_panel）、
 *          3888-3980（_send_free/_send_selected/_sync_loop_controls/_toggle_loop/_loop_worker）。
 * 基线：FB-123..FB-138。
 */
class SendPanel : public QWidget
{
    Q_OBJECT

public:
    /* 构造发送面板。参数说明：bus 是串口总线，table 是命令表（都不接管所有权），parent 是父控件。 */
    explicit SendPanel(SerialBus *bus, joytool::CommandTable *table, QWidget *parent = nullptr);
};
}
