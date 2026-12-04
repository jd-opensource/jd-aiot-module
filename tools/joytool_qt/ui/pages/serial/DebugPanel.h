#pragma once

#include <QWidget>

namespace pages
{
class SerialBus;

/*
 * 监视页：连接控制条 + 设备卡片区 + 日志卡片 + 发送面板 + 命令表。
 * 职责：把各块拼起来，并把日志视图的操作信号落到 LogBuffer 上（过滤、搜索、暂停、清空、保存）。
 * 功能依据：serial_page.py:2120-2315（_build_debug_page/_build_device_cards/_build_log_card）、
 *          2882-3060（收行与过滤）、3097-3176（编译与烧录按钮）。
 * 基线：FB-001..FB-045、FB-283..FB-289，以及日志视图信号的落点。
 */
class DebugPanel : public QWidget
{
    Q_OBJECT

public:
    /* 构造监视页。参数说明：bus 是串口总线（不接管所有权），parent 是父控件。 */
    explicit DebugPanel(SerialBus *bus, QWidget *parent = nullptr);
};
}
