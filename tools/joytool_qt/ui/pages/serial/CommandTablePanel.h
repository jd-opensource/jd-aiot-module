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
 * 命令表：五列表格（备注/HEX/数据/延时/循环）+ 编辑区 + 新增/删除/导入 ini/保存 + 循环发送勾选。
 * 功能依据：serial_page.py:3178-3251（文件与保存）、3243-3253（_save_commands）、3794-4015（表格与编辑）、
 *          3980-4018（sscom ini 导入）。
 * 基线：FB-139..FB-170。
 */
class CommandTablePanel : public QWidget
{
    Q_OBJECT

public:
    /* 构造命令表面板。参数说明：bus 是串口总线，table 是命令表（都不接管所有权），parent 是父控件。 */
    explicit CommandTablePanel(SerialBus *bus, joytool::CommandTable *table, QWidget *parent = nullptr);
};
}
