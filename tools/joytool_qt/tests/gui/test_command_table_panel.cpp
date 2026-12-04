#include <QCheckBox>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHeaderView>
#include <QLineEdit>
#include <QMutex>
#include <QMutexLocker>
#include <QPushButton>
#include <QScrollBar>
#include <QTableWidget>
#include <QtTest>

#include <atomic>

#include "model/command_table.h"
#include "model/log_buffer.h"
#include "model/paths.h"
#include "pages/serial/CommandTablePanel.h"
#include "pages/serial/DebugPanel.h"
#include "pages/serial/SerialBus.h"
#include "protocol/at.h"
#include "transport/byte_port.h"

/*
 * 命令表面板单测（offscreen，不碰硬件）：五列列序、选中载入编辑区、改动写回（去空白/延时回落）、
 * 点列勾选、增加/删除、导入 sscom ini、保存 commands.json、发送本行。
 * 基线：FB-139、FB-141、FB-148..FB-170。
 */
namespace
{
/* 假串口：只关心打开状态与写出的字节。 */
class FakeBytePort : public transport::BytePort
{
public:
    explicit FakeBytePort(QObject *parent = nullptr)
        : transport::BytePort(parent)
    {
    }

    bool openPort(const QString &portName, int baudRate) override
    {
        Q_UNUSED(portName);
        Q_UNUSED(baudRate);
        m_open = true;
        return true;
    }

    void closePort() override
    {
        m_open = false;
    }

    bool isOpen() const override
    {
        return m_open.load();
    }

    qint64 writeBytes(const QByteArray &bytes) override
    {
        QMutexLocker locker(&m_lock);
        m_written += bytes;
        return bytes.size();
    }

    void setDtr(bool high) override
    {
        Q_UNUSED(high);
    }

    void setRts(bool high) override
    {
        Q_UNUSED(high);
    }

    int bytesAvailable() const override
    {
        QMutexLocker locker(&m_lock);
        return m_pending.size();
    }

    QByteArray readBytes(int maxBytes) override
    {
        QMutexLocker locker(&m_lock);
        const QByteArray out = m_pending.left(maxBytes);
        m_pending.remove(0, out.size());
        return out;
    }

    quint16 vendorId() const override
    {
        return 0x303A;
    }

    int readTimeoutMs() const override
    {
        return transport::kSerialReadTimeoutMs;
    }

    /* 会话写出的全部字节。参数：无。返回：字节串副本。 */
    QByteArray written() const
    {
        QMutexLocker locker(&m_lock);
        return m_written;
    }

    /* 喂一段设备字节并通知会话可读。参数：bytes 设备输出。返回：无。 */
    void feed(const QByteArray &bytes)
    {
        {
            QMutexLocker locker(&m_lock);
            m_pending += bytes;
        }
        emit readyRead();
    }

private:
    mutable QMutex m_lock;            /* 保护 m_written 与 m_pending */
    QByteArray m_written;             /* 会话写出的字节 */
    QByteArray m_pending;             /* 还没被会话读走的字节 */
    std::atomic<bool> m_open{false};  /* 端口是否打开 */
};

/* 日志缓冲里是否已经有这一行。参数：buffer 缓冲，text 行文本。返回：命中为真。 */
bool hasLine(joytool::LogBuffer *buffer, const QString &text)
{
    buffer->takeVisibleBatch();
    for (int index = 0; index < buffer->totalCount(); ++index)
    {
        if (buffer->lineAt(index).text == text)
        {
            return true;
        }
    }
    return false;
}

/* 起一次监视并把端口换成假口。参数：bus 总线，port 假口。返回：true 表示端口已打开。 */
bool startMonitor(pages::SerialBus *bus, FakeBytePort *port)
{
    bus->setPortOverride(port);
    if (!bus->startMonitor(QStringLiteral("COM7"), QStringLiteral("115200"), false))
    {
        return false;
    }
    return QTest::qWaitFor([bus]() { return bus->isOpen(); }, 2000);
}

/* 取表格里某格的文字。参数：widget 表格，row 行，column 列。返回：格内文本，没有该格返回空串。 */
QString cellText(QTableWidget *widget, int row, int column)
{
    QTableWidgetItem *item = widget->item(row, column);
    return (item == nullptr) ? QString() : item->text();
}
}

class TestCommandTablePanel : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void tableHasFiveColumnsInBaselineOrder();
    void dataColumnKeepsMinimumWidthAndScrolls();
    void selectionLoadsEditor();
    void applyEditTrimsDataAndFallsBackDelay();
    void clickingLoopColumnFlipsRow();
    void addRowAppendsAndSelects();
    void deleteWithoutSelectionLogsHint();
    void deleteRemovesRowAndClearsEditor();
    void importIniAppendsRowsAndLogs();
    void saveWritesJsonWithTwoSpaceIndent();
    void sendRowWithoutSelectionLogsHint();
    void sendRowSendsSelectedBytes();
    void devRxLineUsesCommandTableSpec();
};

void TestCommandTablePanel::initTestCase()
{
    qRegisterMetaType<transport::SerialState>("transport::SerialState");
}

/*
 * 五列列名与列序 (FB-166)。参数：无。返回：无。
 */
void TestCommandTablePanel::tableHasFiveColumnsInBaselineOrder()
{
    FakeBytePort port;
    pages::SerialBus bus;
    CommandTable table;
    pages::CommandTablePanel panel(&bus, &table);

    QTableWidget *widget = panel.findChild<QTableWidget *>(QStringLiteral("commandTable"));
    QVERIFY(widget != nullptr);
    QCOMPARE(widget->columnCount(), 5);
    QCOMPARE(widget->horizontalHeaderItem(0)->text(), QStringLiteral("循环"));
    QCOMPARE(widget->horizontalHeaderItem(1)->text(), QStringLiteral("HEX"));
    QCOMPARE(widget->horizontalHeaderItem(2)->text(), QStringLiteral("数据"));
    QCOMPARE(widget->horizontalHeaderItem(3)->text(), QStringLiteral("备注"));
    QCOMPARE(widget->horizontalHeaderItem(4)->text(), QStringLiteral("延时ms"));
    QCOMPARE(widget->selectionMode(), QAbstractItemView::SingleSelection);
    QCOMPARE(widget->rowCount(), 0);

    /* 编辑区初值：不循环、HEX 勾选、数据与备注空、延时 1000、没有编辑行 (FB-141)。 */
    QVERIFY(!panel.findChild<QCheckBox *>(QStringLiteral("editLoopCheck"))->isChecked());
    QVERIFY(panel.findChild<QCheckBox *>(QStringLiteral("editHexCheck"))->isChecked());
    QCOMPARE(panel.findChild<QLineEdit *>(QStringLiteral("editDataEdit"))->text(), QString());
    QCOMPARE(panel.findChild<QLineEdit *>(QStringLiteral("editLabelEdit"))->text(), QString());
    QCOMPARE(panel.findChild<QLineEdit *>(QStringLiteral("editDelayEdit"))->text(), QStringLiteral("1000"));
}

/*
 * FB-166 裁决修复：数据列保底 240 像素（实际 280），窄视口出横向滚动条。参数：无。返回：无。
 */
void TestCommandTablePanel::dataColumnKeepsMinimumWidthAndScrolls()
{
    FakeBytePort port;
    pages::SerialBus bus;
    CommandTable table;
    pages::CommandTablePanel panel(&bus, &table);
    QTableWidget *widget = panel.findChild<QTableWidget *>(QStringLiteral("commandTable"));
    QVERIFY(widget != nullptr);

    /* 数据列不能再被压到全局最小 44：基线 width=280 / minwidth=240 (serial_page.py:3392)。 */
    QVERIFY2(widget->horizontalHeader()->sectionSize(2) >= 240,
             qPrintable(QString::number(widget->horizontalHeader()->sectionSize(2))));

    /* 五列固定宽合计 44+44+280+90+56=514；表格压到 200 宽时必须出现横向滚动条。 */
    widget->resize(200, 200);
    QCoreApplication::processEvents();
    QVERIFY2(widget->horizontalScrollBar()->maximum() > 0,
             qPrintable(QString::number(widget->horizontalScrollBar()->maximum())));
}

/*
 * 选中行后编辑区载入该行数据 (FB-165)。参数：无。返回：无。
 */
void TestCommandTablePanel::selectionLoadsEditor()
{
    FakeBytePort port;
    pages::SerialBus bus;
    CommandTable table;
    CommandRow first;
    first.label = QStringLiteral("第一");
    first.hex = true;
    first.data = QStringLiteral("41");
    first.delayMs = 500;
    first.loop = true;
    table.appendRow(first);
    CommandRow second;
    second.label = QStringLiteral("第二");
    second.hex = false;
    second.data = QStringLiteral("boot");
    second.delayMs = 200;
    second.loop = false;
    table.appendRow(second);

    pages::CommandTablePanel panel(&bus, &table);
    QTableWidget *widget = panel.findChild<QTableWidget *>(QStringLiteral("commandTable"));
    widget->selectRow(0);
    QCOMPARE(panel.findChild<QLineEdit *>(QStringLiteral("editDataEdit"))->text(), QStringLiteral("41"));
    QCOMPARE(panel.findChild<QLineEdit *>(QStringLiteral("editDelayEdit"))->text(), QStringLiteral("500"));
    QCOMPARE(cellText(widget, 0, 4), QStringLiteral("500"));

    widget->selectRow(1);
    QCOMPARE(panel.findChild<QLineEdit *>(QStringLiteral("editDataEdit"))->text(), QStringLiteral("boot"));
    QVERIFY(!panel.findChild<QCheckBox *>(QStringLiteral("editHexCheck"))->isChecked());
}

/*
 * 编辑区写回：数据去空白、延时非法回落 1000 (FB-159..FB-161)。参数：无。返回：无。
 */
void TestCommandTablePanel::applyEditTrimsDataAndFallsBackDelay()
{
    FakeBytePort port;
    pages::SerialBus bus;
    CommandTable table;
    CommandRow row;
    row.hex = true;
    row.data = QStringLiteral("41");
    row.delayMs = 1000;
    row.loop = false;
    table.appendRow(row);

    pages::CommandTablePanel panel(&bus, &table);
    QTableWidget *widget = panel.findChild<QTableWidget *>(QStringLiteral("commandTable"));
    widget->selectRow(0);

    panel.findChild<QLineEdit *>(QStringLiteral("editDataEdit"))->setText(QStringLiteral(" 41 "));
    panel.findChild<QLineEdit *>(QStringLiteral("editDelayEdit"))->setText(QStringLiteral("abc"));
    /* 失焦/回车由 editingFinished 触发写回，这里直接发该信号，走的就是界面上的同一条路径 (FB-159)。 */
    QVERIFY(QMetaObject::invokeMethod(panel.findChild<QLineEdit *>(QStringLiteral("editDataEdit")),
                                      "editingFinished"));
    CommandRow written;
    QVERIFY(table.rowAt(0, &written));
    QCOMPARE(written.data, QStringLiteral("41"));
    QCOMPARE(cellText(widget, 0, 2), QStringLiteral("41"));

    panel.findChild<QLineEdit *>(QStringLiteral("editDelayEdit"))->setText(QStringLiteral("500"));
    panel.applyEdit();
    QVERIFY(table.rowAt(0, &written));
    QCOMPARE(written.delayMs, 500);

    /* 编辑区「循环」「HEX」勾选立即写回该行 (FB-157、FB-158)。 */
    panel.findChild<QCheckBox *>(QStringLiteral("editLoopCheck"))->setChecked(true);
    QVERIFY(table.rowAt(0, &written));
    QVERIFY(written.loop);
    QCOMPARE(cellText(widget, 0, 0), QStringLiteral("✓"));
    panel.findChild<QCheckBox *>(QStringLiteral("editHexCheck"))->setChecked(false);
    QVERIFY(table.rowAt(0, &written));
    QVERIFY(!written.hex);
    QCOMPARE(cellText(widget, 0, 1), QString());
}

/*
 * 点「循环」列直接翻转该行勾选 (FB-168)。参数：无。返回：无。
 */
void TestCommandTablePanel::clickingLoopColumnFlipsRow()
{
    FakeBytePort port;
    pages::SerialBus bus;
    CommandTable table;
    CommandRow row;
    row.hex = true;
    row.data = QStringLiteral("41");
    row.loop = false;
    table.appendRow(row);

    pages::CommandTablePanel panel(&bus, &table);
    QTableWidget *widget = panel.findChild<QTableWidget *>(QStringLiteral("commandTable"));
    widget->selectRow(0);
    QVERIFY(QMetaObject::invokeMethod(widget, "cellClicked", Q_ARG(int, 0), Q_ARG(int, 0)));

    CommandRow written;
    QVERIFY(table.rowAt(0, &written));
    QVERIFY(written.loop);
    QCOMPARE(cellText(widget, 0, 0), QStringLiteral("✓"));
    QVERIFY(panel.findChild<QCheckBox *>(QStringLiteral("editLoopCheck"))->isChecked());

    /* 点数据列不翻转任何勾选。 */
    QVERIFY(QMetaObject::invokeMethod(widget, "cellClicked", Q_ARG(int, 0), Q_ARG(int, 2)));
    QVERIFY(table.rowAt(0, &written));
    QVERIFY(written.loop);
}

/*
 * ＋添加：末尾追加默认行并选中载入 (FB-149)。参数：无。返回：无。
 */
void TestCommandTablePanel::addRowAppendsAndSelects()
{
    FakeBytePort port;
    pages::SerialBus bus;
    CommandTable table;
    CommandRow row;
    row.hex = true;
    row.data = QStringLiteral("41");
    table.appendRow(row);

    pages::CommandTablePanel panel(&bus, &table);
    QTableWidget *widget = panel.findChild<QTableWidget *>(QStringLiteral("commandTable"));
    panel.findChild<QPushButton *>(QStringLiteral("addRowButton"))->click();

    QCOMPARE(table.count(), 2);
    CommandRow added;
    QVERIFY(table.rowAt(1, &added));
    QCOMPARE(added.data, QString());
    QVERIFY(added.hex);
    QVERIFY(!added.loop);
    QCOMPARE(added.delayMs, 1000);
    QCOMPARE(widget->rowCount(), 2);
    QCOMPARE(widget->currentRow(), 1);
    QCOMPARE(panel.findChild<QLineEdit *>(QStringLiteral("editDelayEdit"))->text(), QStringLiteral("1000"));
}

/*
 * 未选中删除只提示 (FB-163)。参数：无。返回：无。
 */
void TestCommandTablePanel::deleteWithoutSelectionLogsHint()
{
    FakeBytePort port;
    pages::SerialBus bus;
    CommandTable table;
    CommandRow row;
    row.data = QStringLiteral("41");
    table.appendRow(row);

    pages::CommandTablePanel panel(&bus, &table);
    panel.findChild<QPushButton *>(QStringLiteral("deleteRowButton"))->click();

    QCOMPARE(table.count(), 1);
    QVERIFY(hasLine(bus.logBuffer(), QStringLiteral("!! 未选中要删除的命令行")));
}

/*
 * 删除选中行：行数减一、编辑区清空回默认 (FB-162、FB-164)。参数：无。返回：无。
 */
void TestCommandTablePanel::deleteRemovesRowAndClearsEditor()
{
    FakeBytePort port;
    pages::SerialBus bus;
    CommandTable table;
    for (const QString &data : {QStringLiteral("41"), QStringLiteral("42"), QStringLiteral("43")})
    {
        CommandRow row;
        row.data = data;
        row.delayMs = 700;
        row.loop = true;
        table.appendRow(row);
    }

    pages::CommandTablePanel panel(&bus, &table);
    QTableWidget *widget = panel.findChild<QTableWidget *>(QStringLiteral("commandTable"));
    widget->selectRow(1);
    panel.findChild<QPushButton *>(QStringLiteral("deleteRowButton"))->click();

    QCOMPARE(table.count(), 2);
    QCOMPARE(widget->rowCount(), 2);
    CommandRow first;
    CommandRow second;
    QVERIFY(table.rowAt(0, &first));
    QVERIFY(table.rowAt(1, &second));
    QCOMPARE(first.data, QStringLiteral("41"));
    QCOMPARE(second.data, QStringLiteral("43"));
    QCOMPARE(panel.findChild<QLineEdit *>(QStringLiteral("editDataEdit"))->text(), QString());
    QCOMPARE(panel.findChild<QLineEdit *>(QStringLiteral("editDelayEdit"))->text(), QStringLiteral("1000"));
    QVERIFY(panel.findChild<QCheckBox *>(QStringLiteral("editHexCheck"))->isChecked());
    QVERIFY(!panel.findChild<QCheckBox *>(QStringLiteral("editLoopCheck"))->isChecked());
}

/*
 * 导入 sscom ini：N1/N101 配对成行、循环默认勾选、提示条数 (FB-151..FB-153)。
 * 参数：无。返回：无。
 */
void TestCommandTablePanel::importIniAppendsRowsAndLogs()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString iniPath = dir.filePath(QStringLiteral("sscom.ini"));
    QFile ini(iniPath);
    QVERIFY(ini.open(QIODevice::WriteOnly));
    /* sscom 用 GBK 存中文；这里内容全 ASCII，等价于 GBK 解码结果。 */
    ini.write("N1=H,41 42\nN2=T,\nN101=1,mac,500\nN102=2,\n");
    ini.close();

    FakeBytePort port;
    pages::SerialBus bus;
    CommandTable table;
    pages::CommandTablePanel panel(&bus, &table);
    const int imported = panel.importIniFile(iniPath);

    QCOMPARE(imported, 1);
    QCOMPARE(table.count(), 1);
    CommandRow row;
    QVERIFY(table.rowAt(0, &row));
    QCOMPARE(row.data, QStringLiteral("41 42"));
    QVERIFY(row.hex);
    QVERIFY(row.loop);
    QCOMPARE(row.delayMs, 500);
    QCOMPARE(row.label, QStringLiteral("mac"));
    QVERIFY(hasLine(bus.logBuffer(), QStringLiteral("从 ini 导入 1 条命令 (记得点'保存')")));

    /* 不是 ini 的文件要报失败，不改命令表。 */
    const QString badPath = dir.filePath(QStringLiteral("bad.txt"));
    const int before = table.count();
    QCOMPARE(panel.importIniFile(badPath), 0);
    QCOMPARE(table.count(), before);
    QVERIFY(hasLine(bus.logBuffer(), QStringLiteral("!! 导入 ini 失败: 打不开 ini 文件: ") + badPath));
}

/*
 * 保存：程序目录 commands.json、两空格缩进、中文不转义 (FB-148)。参数：无。返回：无。
 */
void TestCommandTablePanel::saveWritesJsonWithTwoSpaceIndent()
{
    const QString path = QDir(paths::appDir()).filePath(QStringLiteral("commands.json"));
    /* 程序目录里的文件可能是从 Qt 资源播种出来的只读副本，先确保可写（应用侧在 DebugPanel 里补同一步）。 */
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser
                                     | QFile::ReadGroup | QFile::ReadOther);
    QFile backup(path);
    const bool hadOriginal = QFileInfo::exists(path);
    QByteArray original;
    if (hadOriginal && backup.open(QIODevice::ReadOnly))
    {
        original = backup.readAll();
        backup.close();
    }

    FakeBytePort port;
    pages::SerialBus bus;
    CommandTable table;
    CommandRow row;
    row.label = QStringLiteral("获取MAC");
    row.hex = true;
    row.data = QStringLiteral("41 54");
    row.delayMs = 800;
    row.loop = true;
    table.appendRow(row);

    pages::CommandTablePanel panel(&bus, &table);
    panel.findChild<QPushButton *>(QStringLiteral("saveCommandsButton"))->click();
    QVERIFY(hasLine(bus.logBuffer(), QStringLiteral("命令已保存 (1 条) -> commands.json")));

    QFile saved(path);
    QVERIFY(saved.open(QIODevice::ReadOnly));
    const QString text = QString::fromUtf8(saved.readAll());
    saved.close();
    QVERIFY2(text.contains(QStringLiteral("\n  {")), qPrintable(text));
    QVERIFY2(text.contains(QStringLiteral("\"label\": \"获取MAC\"")), qPrintable(text));
    QVERIFY(!text.contains(QStringLiteral("\\u")));

    /* 用完把程序目录恢复原状：原来有就写回原字节，原来没有就删掉（下次启动会从资源重新播种）。 */
    if (hadOriginal)
    {
        QFile restore(path);
        QVERIFY(restore.open(QIODevice::WriteOnly | QIODevice::Truncate));
        restore.write(original);
        restore.close();
    }
    else
    {
        QFile::remove(path);
    }
}

/*
 * 未选中「发送本行」只提示 (FB-155)。参数：无。返回：无。
 */
void TestCommandTablePanel::sendRowWithoutSelectionLogsHint()
{
    FakeBytePort port;
    pages::SerialBus bus;
    CommandTable table;
    pages::CommandTablePanel panel(&bus, &table);
    panel.findChild<QPushButton *>(QStringLiteral("sendRowButton"))->click();

    QVERIFY(port.written().isEmpty());
    QVERIFY(hasLine(bus.logBuffer(), QStringLiteral("!! 未选中要发送的命令行")));
}

/*
 * 「发送本行」把选中行按该行 HEX 标志发出去 (FB-154)。参数：无。返回：无。
 */
void TestCommandTablePanel::sendRowSendsSelectedBytes()
{
    FakeBytePort port;
    pages::SerialBus bus;
    QVERIFY(startMonitor(&bus, &port));

    CommandTable table;
    CommandRow row;
    row.hex = true;
    row.data = QStringLiteral("41");
    table.appendRow(row);
    pages::CommandTablePanel panel(&bus, &table);
    QTableWidget *widget = panel.findChild<QTableWidget *>(QStringLiteral("commandTable"));
    widget->selectRow(0);
    panel.findChild<QPushButton *>(QStringLiteral("sendRowButton"))->click();

    QCOMPARE(port.written(), QByteArray("\x41", 1));
    QVERIFY(hasLine(bus.logBuffer(), QStringLiteral("PC-TX> 41")));
}

/*
 * 回包名与 fmt 解码：监视页的 DEV-RX 行用的是命令表里的名称与解码类型 (FB-140、FB-145、FB-147)。
 * 参数：无。返回：无；程序目录没有命令表时跳过（应用首次启动会从 Qt 资源播种一份）。
 */
void TestCommandTablePanel::devRxLineUsesCommandTableSpec()
{
    const QString appPath = QDir(paths::appDir()).filePath(QStringLiteral("commands.json"));
    if (!QFileInfo::exists(appPath))
    {
        const QString repoPath = QDir(QCoreApplication::applicationDirPath())
                                     .absoluteFilePath(QStringLiteral("../../resources/commands.json"));
        CommandTable seeder;
        QString error;
        seeder.seedFromTemplate(repoPath, appPath, &error);
        QFile::setPermissions(appPath, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser
                                           | QFile::WriteUser | QFile::ReadGroup | QFile::ReadOther);
    }
    if (!QFileInfo::exists(appPath))
    {
        QSKIP("程序目录没有 commands.json，跳过回包映射检查");
    }

    FakeBytePort port;
    pages::SerialBus bus;
    QVERIFY(startMonitor(&bus, &port));
    pages::DebugPanel panel(&bus);
    panel.show();

    /* 0x8104 = 「获取WiFi状态」的回包字（请求 0x0104 | 0x8000），fmt=u8，负载 1 解出 1。 */
    port.feed(protocol::buildAtFrame(0x8104, QByteArray("\x01", 1)));
    QVERIFY(QTest::qWaitFor(
        [&bus]()
        {
            bus.logBuffer()->takeVisibleBatch();
            for (int index = 0; index < bus.logBuffer()->totalCount(); ++index)
            {
                if (bus.logBuffer()->lineAt(index).text.contains(QStringLiteral("0x8104 获取WiFi状态")))
                {
                    return true;
                }
            }
            return false;
        },
        2000));

    bus.logBuffer()->takeVisibleBatch();
    for (int index = 0; index < bus.logBuffer()->totalCount(); ++index)
    {
        const QString line = bus.logBuffer()->lineAt(index).text;
        if (!line.contains(QStringLiteral("0x8104 获取WiFi状态")))
        {
            continue;
        }
        QVERIFY2(line.startsWith(QStringLiteral("DEV-RX> 41 54 00 01 81 04")), qPrintable(line));
        QVERIFY2(line.endsWith(QStringLiteral("len=1 = 1")), qPrintable(line));
    }
    panel.hide();
}

QTEST_MAIN(TestCommandTablePanel)
#include "test_command_table_panel.moc"
