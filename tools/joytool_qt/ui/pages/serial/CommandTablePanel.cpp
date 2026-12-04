#include "pages/serial/CommandTablePanel.h"

#include <QCheckBox>
#include <QDir>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

#include "model/log_buffer.h"
#include "model/paths.h"
#include "pages/serial/SendPanel.h"
#include "pages/serial/SerialBus.h"

/*
 * 命令表：五列表格 + 编辑区 + ＋添加/保存/导入 ini；双击行或「发送本行」直接发。
 * 数据流向（箭头向右表示调用/数据方向）：
 *   选中行 ─► 编辑区载入 ─► 失焦/回车/勾选 ─► applyEdit ─► CommandTable::setRow ─► 刷新该行
 *   发送本行/双击 ─► sendUserData ─► SerialBus::writeRaw ─► 串口
 * 基线：FB-139..FB-170。
 */
namespace pages
{
namespace
{
/* 五列列序与列宽逐字对齐 Python (serial_page.py:3384-3397)。 */
const char *const kColumnLoop = "循环";
const char *const kColumnHex = "HEX";
const char *const kColumnData = "数据";
const char *const kColumnLabel = "备注";
const char *const kColumnDelay = "延时ms";
constexpr int kLoopColumnWidth = 44;
constexpr int kHexColumnWidth = 44;
constexpr int kDataColumnWidth = 280;
constexpr int kLabelColumnWidth = 90;
constexpr int kDelayColumnWidth = 56;
/* 勾选列显示「✓」，未勾选为空 (serial_page.py:3800-3801)。 */
const char *const kCheckMark = "✓";

/* 写一格只读文本：表格本身不允许就地编辑，改数据一律走编辑区。 */
void setCellText(QTableWidget *widget, int row, int column, const QString &text, int align)
{
    QTableWidgetItem *item = widget->item(row, column);
    if (item == nullptr)
    {
        item = new QTableWidgetItem();
        widget->setItem(row, column, item);
    }
    item->setText(text);
    item->setTextAlignment(align);
    item->setFlags(Qt::ItemIsSelectable | Qt::ItemIsEnabled);
}
}

/*
 * 构造命令表面板。参数：bus 串口总线，table 命令表，parent 父控件。返回：无。
 */
CommandTablePanel::CommandTablePanel(SerialBus *bus, CommandTable *table, QWidget *parent)
    : QWidget(parent)
    , m_bus(bus)
    , m_table(table)
{
    setObjectName(QStringLiteral("commandTablePanel"));

    QVBoxLayout *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);
    buildTable();
    layout->addWidget(m_tableWidget, 1);
    layout->addWidget(buildEditor());

    connect(m_tableWidget, &QTableWidget::cellClicked, this, &CommandTablePanel::onCellClicked);
    connect(m_tableWidget, &QTableWidget::currentCellChanged, this,
            [this](int row, int, int, int)
            {
                onSelectionChanged(row);
            });
    refreshTable();
    clearEditor();
}

/*
 * 写回编辑区。参数：无。返回：无。
 */
void CommandTablePanel::applyEdit()
{
    /* 业务条件：没有正在编辑的行（未选中或刚删掉），改动无处可写。 */
    if (m_editingRow < 0 || m_editingRow >= m_table->count())
    {
        return;
    }
    CommandRow row;
    row.label = m_labelEdit->text();
    row.hex = m_hexCheck->isChecked();
    row.data = m_dataEdit->text().trimmed();          /* 数据去首尾空白 (serial_page.py:3843) */
    row.delayMs = delayMsFromText(m_delayEdit->text());  /* 延时非法按 1000 (serial_page.py:3837-3839) */
    row.loop = m_loopCheck->isChecked();
    m_table->setRow(m_editingRow, row);
    refreshRow(m_editingRow);
    /* 写回即通知：监视页的回包名称/解码类型要跟着这张表走，不能等下次启动。 */
    emit tableChanged();
}

/*
 * 导入指定 ini。参数：path ini 路径。返回：导入条数。
 */
int CommandTablePanel::importIniFile(const QString &path)
{
    QString error;
    const int imported = m_table->importIni(path, &error);
    /* 业务条件：读文件失败（不是 sscom ini 或打不开），只报失败不重建表格 (serial_page.py:4014-4015)。 */
    if (!error.isEmpty())
    {
        m_bus->log(joytool::LogLevel::Monitor, QStringLiteral("!! 导入 ini 失败: ") + error);
        return imported;
    }
    /* 业务条件：真导入了行才重建表格，0 条时表格保持原样 (serial_page.py:4011-4012)。 */
    if (imported > 0)
    {
        refreshTable();
        emit tableChanged();
    }
    m_bus->log(joytool::LogLevel::Monitor,
               QStringLiteral("从 ini 导入 %1 条命令 (记得点'保存')").arg(imported));
    return imported;
}

/*
 * 建表格。参数：无。返回：无。
 */
void CommandTablePanel::buildTable()
{
    m_tableWidget = new QTableWidget(this);
    m_tableWidget->setObjectName(QStringLiteral("commandTable"));
    m_tableWidget->setColumnCount(5);
    m_tableWidget->setHorizontalHeaderLabels({QString::fromUtf8(kColumnLoop),
                                             QString::fromUtf8(kColumnHex),
                                             QString::fromUtf8(kColumnData),
                                             QString::fromUtf8(kColumnLabel),
                                             QString::fromUtf8(kColumnDelay)});
    m_tableWidget->verticalHeader()->setVisible(false);
    m_tableWidget->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_tableWidget->setSelectionMode(QAbstractItemView::SingleSelection);
    m_tableWidget->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_tableWidget->setWordWrap(false);
    /* 每列各按源码宽度固定，不再用全局 44 当最小宽：数据列 280（源码 minwidth=240），
       五列合计 514，面板比这更窄时自然出现横向滚动条 (serial_page.py:3384-3399)。 */
    const int columnWidths[] = {kLoopColumnWidth, kHexColumnWidth, kDataColumnWidth,
                                kLabelColumnWidth, kDelayColumnWidth};
    m_tableWidget->horizontalHeader()->setMinimumSectionSize(kLoopColumnWidth);
    for (int column = 0; column < 5; ++column)
    {
        m_tableWidget->horizontalHeader()->setSectionResizeMode(column, QHeaderView::Fixed);
        m_tableWidget->setColumnWidth(column, columnWidths[column]);
    }
}

/*
 * 建编辑区与底部按钮。参数：无。返回：装好的容器控件。
 */
QWidget *CommandTablePanel::buildEditor()
{
    QWidget *area = new QWidget(this);
    area->setObjectName(QStringLiteral("commandEditor"));
    QVBoxLayout *layout = new QVBoxLayout(area);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);

    QHBoxLayout *top = new QHBoxLayout;
    QLabel *selectedCaption = new QLabel(QStringLiteral("选中行"), area);
    selectedCaption->setObjectName(QStringLiteral("commandCaption"));
    top->addWidget(selectedCaption);
    m_loopCheck = new QCheckBox(QStringLiteral("循环"), area);
    m_loopCheck->setObjectName(QStringLiteral("editLoopCheck"));
    top->addWidget(m_loopCheck);
    m_hexCheck = new QCheckBox(QStringLiteral("HEX"), area);
    m_hexCheck->setObjectName(QStringLiteral("editHexCheck"));
    m_hexCheck->setChecked(true);    /* 编辑区 HEX 初值勾选 (serial_page.py:603) */
    top->addWidget(m_hexCheck);
    m_dataEdit = new QLineEdit(area);
    m_dataEdit->setObjectName(QStringLiteral("editDataEdit"));
    top->addWidget(m_dataEdit, 1);
    QPushButton *sendRowButton = new QPushButton(QStringLiteral("发送本行"), area);
    sendRowButton->setObjectName(QStringLiteral("sendRowButton"));
    top->addWidget(sendRowButton);
    layout->addLayout(top);

    QHBoxLayout *bottom = new QHBoxLayout;
    QLabel *labelCaption = new QLabel(QStringLiteral("备注"), area);
    labelCaption->setObjectName(QStringLiteral("commandCaption"));
    bottom->addWidget(labelCaption);
    m_labelEdit = new QLineEdit(area);
    m_labelEdit->setObjectName(QStringLiteral("editLabelEdit"));
    bottom->addWidget(m_labelEdit, 1);
    QLabel *delayCaption = new QLabel(QStringLiteral("延时 ms"), area);
    delayCaption->setObjectName(QStringLiteral("commandCaption"));
    bottom->addWidget(delayCaption);
    m_delayEdit = new QLineEdit(area);
    m_delayEdit->setObjectName(QStringLiteral("editDelayEdit"));
    m_delayEdit->setMaximumWidth(90);
    bottom->addWidget(m_delayEdit);
    QPushButton *deleteButton = new QPushButton(QStringLiteral("✕ 删除"), area);
    deleteButton->setObjectName(QStringLiteral("deleteRowButton"));
    bottom->addWidget(deleteButton);
    layout->addLayout(bottom);

    QHBoxLayout *actions = new QHBoxLayout;
    QPushButton *addButton = new QPushButton(QStringLiteral("＋添加"), area);
    addButton->setObjectName(QStringLiteral("addRowButton"));
    actions->addWidget(addButton);
    QPushButton *saveButton = new QPushButton(QStringLiteral("保存"), area);
    saveButton->setObjectName(QStringLiteral("saveCommandsButton"));
    actions->addWidget(saveButton);
    QPushButton *importButton = new QPushButton(QStringLiteral("导入 ini"), area);
    importButton->setObjectName(QStringLiteral("importIniButton"));
    actions->addWidget(importButton);
    actions->addStretch(1);
    layout->addLayout(actions);

    /* 编辑区三个开关/输入改动即写回：失焦或回车都算完成一次编辑。 */
    connect(m_loopCheck, &QCheckBox::toggled, this, &CommandTablePanel::applyEdit);
    connect(m_hexCheck, &QCheckBox::toggled, this, &CommandTablePanel::applyEdit);
    connect(m_dataEdit, &QLineEdit::editingFinished, this, &CommandTablePanel::applyEdit);
    connect(m_labelEdit, &QLineEdit::editingFinished, this, &CommandTablePanel::applyEdit);
    connect(m_delayEdit, &QLineEdit::editingFinished, this, &CommandTablePanel::applyEdit);
    connect(sendRowButton, &QPushButton::clicked, this, &CommandTablePanel::sendSelectedRow);
    connect(deleteButton, &QPushButton::clicked, this, &CommandTablePanel::deleteSelected);
    connect(addButton, &QPushButton::clicked, this, &CommandTablePanel::addRow);
    connect(saveButton, &QPushButton::clicked, this, &CommandTablePanel::saveTable);
    connect(importButton, &QPushButton::clicked, this, &CommandTablePanel::chooseAndImportIni);
    connect(m_tableWidget, &QTableWidget::cellDoubleClicked, this, [this](int, int)
    {
        sendSelectedRow();
    });
    return area;
}

/*
 * 全量重建表格。参数：无。返回：无。
 */
void CommandTablePanel::refreshTable()
{
    const QSignalBlocker blocker(m_tableWidget);
    m_tableWidget->setRowCount(m_table->count());
    for (int index = 0; index < m_table->count(); ++index)
    {
        refreshRow(index);
    }
}

/*
 * 刷新一行。参数：index 行号。返回：无。
 */
void CommandTablePanel::refreshRow(int index)
{
    CommandRow row;
    if (!m_table->rowAt(index, &row))
    {
        return;
    }
    setCellText(m_tableWidget, index, 0, row.loop ? QString::fromUtf8(kCheckMark) : QString(),
                Qt::AlignCenter);
    setCellText(m_tableWidget, index, 1, row.hex ? QString::fromUtf8(kCheckMark) : QString(),
                Qt::AlignCenter);
    setCellText(m_tableWidget, index, 2, row.data, Qt::AlignLeft | Qt::AlignVCenter);
    setCellText(m_tableWidget, index, 3, row.label, Qt::AlignLeft | Qt::AlignVCenter);
    setCellText(m_tableWidget, index, 4, QString::number(row.delayMs),
                Qt::AlignCenter);
}

/*
 * 载入编辑区。参数：index 行号。返回：无。
 */
void CommandTablePanel::loadEditor(int index)
{
    CommandRow row;
    if (!m_table->rowAt(index, &row))
    {
        clearEditor();
        return;
    }
    /* 载入时不要把「控件变了」当用户编辑写回去，否则会拿旧值覆盖正在载入的行。 */
    const QSignalBlocker loopBlocker(m_loopCheck);
    const QSignalBlocker hexBlocker(m_hexCheck);
    m_loopCheck->setChecked(row.loop);
    m_hexCheck->setChecked(row.hex);
    m_dataEdit->setText(row.data);
    m_labelEdit->setText(row.label);
    m_delayEdit->setText(QString::number(row.delayMs));
    m_editingRow = index;
}

/*
 * 清空编辑区。参数：无。返回：无。
 */
void CommandTablePanel::clearEditor()
{
    const QSignalBlocker loopBlocker(m_loopCheck);
    const QSignalBlocker hexBlocker(m_hexCheck);
    m_editingRow = -1;
    m_loopCheck->setChecked(false);
    m_hexCheck->setChecked(true);
    m_dataEdit->clear();
    m_labelEdit->clear();
    m_delayEdit->setText(QStringLiteral("1000"));
}

/*
 * 点单元格。参数：row 行号，column 列号。返回：无。
 */
void CommandTablePanel::onCellClicked(int row, int column)
{
    /* 业务条件：只有第 0 列（循环）与第 1 列（HEX）是就地勾选，其它列只做选中 (serial_page.py:3861-3862)。 */
    if (column != 0 && column != 1)
    {
        return;
    }
    CommandRow command;
    if (!m_table->rowAt(row, &command))
    {
        return;
    }
    if (column == 0)
    {
        command.loop = !command.loop;
    }
    else
    {
        command.hex = !command.hex;
    }
    m_table->setRow(row, command);
    refreshRow(row);
    emit tableChanged();
    /* 业务条件：该行正被编辑时要同步编辑区，否则接着失焦写回会把刚点的勾选覆盖掉。 */
    if (m_editingRow == row)
    {
        const QSignalBlocker loopBlocker(m_loopCheck);
        const QSignalBlocker hexBlocker(m_hexCheck);
        m_loopCheck->setChecked(command.loop);
        m_hexCheck->setChecked(command.hex);
    }
}

/*
 * 选中行变化。参数：row 新行号，-1 表示没选。返回：无。
 */
void CommandTablePanel::onSelectionChanged(int row)
{
    /* 业务条件：表格被清空重建时会报 -1，这时编辑区跟着清空。 */
    if (row < 0)
    {
        clearEditor();
        return;
    }
    loadEditor(row);
}

/*
 * 发选中行。参数：无。返回：无。
 */
void CommandTablePanel::sendSelectedRow()
{
    applyEdit();
    const int index = currentRow();
    /* 业务条件：没选中行就只提示，不发 (serial_page.py:3916-3917)。 */
    if (index < 0)
    {
        m_bus->log(joytool::LogLevel::Monitor, QStringLiteral("!! 未选中要发送的命令行"));
        return;
    }
    CommandRow row;
    if (!m_table->rowAt(index, &row))
    {
        return;
    }
    /* 文本行按该行自己的 HEX 标志发，不追加 CRLF (serial_page.py:3920)。 */
    sendUserData(m_bus, row.data, row.hex, false);
}

/*
 * 添加一行。参数：无。返回：无。
 */
void CommandTablePanel::addRow()
{
    applyEdit();
    m_table->appendDefaultRow();
    refreshTable();
    emit tableChanged();
    const int last = m_table->count() - 1;
    m_tableWidget->selectRow(last);
    m_tableWidget->scrollToBottom();
    loadEditor(last);
}

/*
 * 删除选中行。参数：无。返回：无。
 */
void CommandTablePanel::deleteSelected()
{
    const int index = currentRow();
    /* 业务条件：没选中行就只提示，不动命令表 (serial_page.py:3881-3882)。 */
    if (index < 0)
    {
        m_bus->log(joytool::LogLevel::Monitor, QStringLiteral("!! 未选中要删除的命令行"));
        return;
    }
    m_table->removeRow(index);
    clearEditor();
    refreshTable();
    emit tableChanged();
}

/*
 * 保存命令表。参数：无。返回：无。
 */
void CommandTablePanel::saveTable()
{
    applyEdit();
    QString error;
    /* 业务条件：写文件失败只提示，内存里的表保持原样 (serial_page.py:3250-3251)。 */
    if (!m_table->save(commandsPath(), &error))
    {
        m_bus->log(joytool::LogLevel::Monitor, QStringLiteral("!! 保存命令失败: ") + error);
        return;
    }
    m_bus->log(joytool::LogLevel::Monitor,
               QStringLiteral("命令已保存 (%1 条) -> commands.json").arg(m_table->count()));
    emit tableChanged();
}

/*
 * 选 ini 并导入。参数：无。返回：无。
 */
void CommandTablePanel::chooseAndImportIni()
{
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("选择 sscom ini"), paths::appDir(),
        QStringLiteral("ini (*.ini);;所有文件 (*.*)"));
    /* 业务条件：用户点了取消，命令表不变 (serial_page.py:3983-3984)。 */
    if (path.isEmpty())
    {
        return;
    }
    importIniFile(path);
}

/*
 * 命令表文件路径。参数：无。返回：程序目录下的 commands.json。
 */
QString CommandTablePanel::commandsPath() const
{
    return QDir(paths::appDir()).filePath(QStringLiteral("commands.json"));
}

/*
 * 当前选中行。参数：无。返回：行号，-1 表示没选。
 */
int CommandTablePanel::currentRow() const
{
    return m_tableWidget->currentRow();
}
}
