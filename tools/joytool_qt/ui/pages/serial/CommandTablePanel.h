#pragma once

#include <QString>
#include <QWidget>

#include "model/command_table.h"

class QCheckBox;
class QLineEdit;
class QPushButton;
class QTableWidget;

namespace pages
{
class SerialBus;
}

namespace pages
{

/*
 * 命令表：五列表格（循环/HEX/数据/备注/延时ms）+ 编辑区 + ＋添加/保存/导入 ini。
 * 功能依据：serial_page.py:3293-3410（_build_send_panel 里的表格与编辑区）、3794-3888（编辑/增删/重建）、
 *          3888-3920（_send_free/_send_selected）、3979-4015（sscom ini 导入）。
 * 线程：只在界面线程用；发送经 SerialBus，串口写在总线的工作线程里做。
 * 数据流向（箭头向右表示调用/数据方向）：
 *   表格选中行 ─► 编辑区载入 ─► 失焦/回车/勾选 ─► applyEdit ─► CommandTable::setRow
 *   发送本行/双击 ─► sendUserData ─► SerialBus::writeRaw ─► 串口
 * 基线：FB-139..FB-170。
 */
class CommandTablePanel : public QWidget
{
    Q_OBJECT

public:
    /* 构造命令表面板。参数说明：bus 是串口总线，table 是命令表（都不接管所有权），parent 是父控件。 */
    explicit CommandTablePanel(SerialBus *bus, CommandTable *table, QWidget *parent = nullptr);

    /* 把编辑区当前值写回编辑行；没在编辑就什么也不做（保存/发送/增删前都要先调）。 */
    void applyEdit();
    /* 直接导入指定 ini 文件；返回导入条数。界面按钮走文件对话框，单测直接传路径。 */
    int importIniFile(const QString &path);

signals:
    /* 命令表内容变了（编辑写回/点列勾选/增删/导入/保存）。监视页据此重建回包名称与解码映射。 */
    void tableChanged();

private:
    /* 造五列表格。返回：无；表格成员在这里建好。 */
    void buildTable();
    /* 造两排编辑区与底部按钮。返回：装好的容器控件。 */
    QWidget *buildEditor();
    /* 按命令表全量重建所有行 (serial_page.py:3803-3807)。 */
    void refreshTable();
    /* 只刷新一行显示。参数说明：index 行号。 */
    void refreshRow(int index);
    /* 把某行载入编辑区 (serial_page.py:3809-3817)。参数说明：index 行号。 */
    void loadEditor(int index);
    /* 编辑区清空并复位默认值 (serial_page.py:3819-3825)。 */
    void clearEditor();
    /* 点表格第 0/1 列直接切换该行勾选 (serial_page.py:3855-3868)。 */
    void onCellClicked(int row, int column);
    /* 选中行变化时载入编辑区 (serial_page.py:3850-3853)。 */
    void onSelectionChanged(int row);
    /* 发当前选中行；未选中只提示 (serial_page.py:3902-3920)。 */
    void sendSelectedRow();
    /* ＋添加一行并选中它 (serial_page.py:3870-3877)。 */
    void addRow();
    /* 删除选中行 (serial_page.py:3879-3886)。 */
    void deleteSelected();
    /* 保存到程序目录 commands.json (serial_page.py:3243-3251)。 */
    void saveTable();
    /* 弹文件对话框选 ini 再导入 (serial_page.py:3980-4015)。 */
    void chooseAndImportIni();
    /* 程序目录下的 commands.json 路径 (serial_page.py:3178-3179)。 */
    QString commandsPath() const;
    /* 当前选中行，-1 表示没选。 */
    int currentRow() const;

    SerialBus *m_bus = nullptr;             /* 串口总线，不接管所有权 */
    CommandTable *m_table = nullptr;        /* 命令表，不接管所有权 */
    QTableWidget *m_tableWidget = nullptr;  /* 五列命令表 */
    QCheckBox *m_loopCheck = nullptr;       /* 编辑区「循环」 */
    QCheckBox *m_hexCheck = nullptr;        /* 编辑区「HEX」 */
    QLineEdit *m_dataEdit = nullptr;        /* 编辑区「数据」 */
    QLineEdit *m_labelEdit = nullptr;       /* 编辑区「备注」 */
    QLineEdit *m_delayEdit = nullptr;       /* 编辑区「延时 ms」 */
    int m_editingRow = -1;                  /* 编辑区当前对应的行号，-1 表示没在编辑 */
};
}
