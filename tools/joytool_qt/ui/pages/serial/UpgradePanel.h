#pragma once

#include <QWidget>

namespace pages
{
class SerialBus;

/*
 * 升级页：ESP-IDF 工具切换（编译/烧录）、LOTA 文件选择与进度、CIAS 分片桥接与取消。
 * 功能依据：serial_page.py:3410-3794（_build_upgrade_page/_build_lota_panel/_lota_worker）。
 * 基线：FB-254..FB-282。
 */
class UpgradePanel : public QWidget
{
    Q_OBJECT

public:
    /* 构造升级页。参数说明：bus 是串口总线（不接管所有权），parent 是父控件。 */
    explicit UpgradePanel(SerialBus *bus, QWidget *parent = nullptr);
};
}
