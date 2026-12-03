#include "model/command_table.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

namespace
{
/* 命令表测试夹具：两行与 tools/joytool/commands.json 的字段名、取值逐字一致。 */
const char kFixtureTable[] =
    "[\n"
    "  {\n"
    "    \"label\": \"\xE8\x8E\xB7\xE5\x8F\x96MAC\",\n"
    "    \"hex\": true,\n"
    "    \"data\": \"41 54 00 01 01 01 00 00 98\",\n"
    "    \"delay_ms\": 1000,\n"
    "    \"loop\": true,\n"
    "    \"fmt\": \"str\"\n"
    "  },\n"
    "  {\n"
    "    \"label\": \"\xE8\x8E\xB7\xE5\x8F\x96\xE6\x97\xB6\xE9\x97\xB4\",\n"
    "    \"hex\": true,\n"
    "    \"data\": \"41 54 00 01 01 02 00 00 99\",\n"
    "    \"delay_ms\": 1500,\n"
    "    \"loop\": false,\n"
    "    \"fmt\": \"u32\"\n"
    "  }\n"
    "]\n";

/* 往指定路径写一段字节，测试夹具与结果文件都走这里。 */
bool writeBytes(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        return false;
    }
    return file.write(bytes) == bytes.size();
}

/* 读回整份文件字节，用来核对写出的文本格式。 */
QByteArray readBytes(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        return QByteArray();
    }
    return file.readAll();
}
}

class TestCommandTableJson : public QObject
{
    Q_OBJECT

private slots:
    void loadReadsFixtureRows();
    void loadFillsMissingColumns();
    void loadMissingFileFails();
    void loadBrokenJsonFails();
    void loadTopLevelObjectFails();
    void saveWritesPythonStyleJson();
    void saveKeepsExtraFields();
    void roundTripKeepsRowValues();
    void seedCopiesTemplateToMissingTarget();
    void seedSamePathIsNoop();
    void seedReportsMissingTemplate();
    void seedKeepsExistingTarget();
    void setRowReplacesWholeRow();
    void appendDefaultRowMatchesBaseline();
    void removeRowChecksIndex();
    void commandRowFromFieldsNormalizes();
    void delayFromTextFallsBackToDefault();
    void rspSpecMapsRequestAid();
    void rspSpecUsesResponseLabel();
    void rspSpecClearsConflictingName();
    void rspSpecSkipsRowsWithoutFmt();
};

void TestCommandTableJson::loadReadsFixtureRows()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("commands.json"));
    QVERIFY(writeBytes(path, QByteArray(kFixtureTable)));

    CommandTable table;
    QString error;
    QVERIFY2(table.load(path, &error), qPrintable(error));
    QCOMPARE(table.count(), 2);

    CommandRow first;
    QVERIFY(table.rowAt(0, &first));
    QCOMPARE(first.label, QStringLiteral("获取MAC"));
    QCOMPARE(first.hex, true);
    QCOMPARE(first.data, QStringLiteral("41 54 00 01 01 01 00 00 98"));
    QCOMPARE(first.delayMs, 1000);
    QCOMPARE(first.loop, true);

    CommandRow second;
    QVERIFY(table.rowAt(1, &second));
    QCOMPARE(second.label, QStringLiteral("获取时间"));
    QCOMPARE(second.delayMs, 1500);
    QCOMPARE(second.loop, false);
}

void TestCommandTableJson::loadFillsMissingColumns()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("commands.json"));
    QVERIFY(writeBytes(path, QByteArray("[{\"label\":\"only-label\"}]")));

    CommandTable table;
    QString error;
    QVERIFY2(table.load(path, &error), qPrintable(error));
    CommandRow row;
    QVERIFY(table.rowAt(0, &row));
    QCOMPARE(row.label, QStringLiteral("only-label"));
    QCOMPARE(row.hex, true);
    QCOMPARE(row.data, QString());
    QCOMPARE(row.delayMs, 1000);
    QCOMPARE(row.loop, true);
}

void TestCommandTableJson::loadMissingFileFails()
{
    QTemporaryDir dir;
    CommandTable table;
    QString error;
    QCOMPARE(table.load(dir.filePath(QStringLiteral("nope.json")), &error), false);
    QCOMPARE(table.count(), 0);
    QVERIFY(!error.isEmpty());
}

void TestCommandTableJson::loadBrokenJsonFails()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("broken.json"));
    QVERIFY(writeBytes(path, QByteArray("[\n  {\n")));

    CommandTable table;
    QString error;
    QCOMPARE(table.load(path, &error), false);
    QCOMPARE(table.count(), 0);
    QVERIFY(!error.isEmpty());
}

void TestCommandTableJson::loadTopLevelObjectFails()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("object.json"));
    QVERIFY(writeBytes(path, QByteArray("{}")));

    CommandTable table;
    QString error;
    QCOMPARE(table.load(path, &error), false);
    QCOMPARE(table.count(), 0);
}

void TestCommandTableJson::saveWritesPythonStyleJson()
{
    QTemporaryDir dir;
    const QString source = dir.filePath(QStringLiteral("commands.json"));
    const QString saved = dir.filePath(QStringLiteral("saved.json"));
    QVERIFY(writeBytes(source, QByteArray(kFixtureTable)));

    CommandTable table;
    QString error;
    QVERIFY2(table.load(source, &error), qPrintable(error));
    QVERIFY2(table.save(saved, &error), qPrintable(error));
    const QByteArray text = readBytes(saved);
    QVERIFY(!text.isEmpty());

    QVERIFY(!text.startsWith("\xEF\xBB\xBF"));                              // 无 BOM
    QVERIFY2(text.contains("\"delay_ms\": 1000"), text.constData());        // 整数字段原样写整数
    QVERIFY2(text.contains(QStringLiteral("获取MAC").toUtf8()), text.constData());  // 中文不转义
    QVERIFY2(text.startsWith("[\n  {\n    \""), text.constData());          // 顶层两空格缩进
    QVERIFY2(!text.contains("\n        \""), text.constData());            // 不能残留 Qt 的 8 空格缩进
    QVERIFY(!text.endsWith('\n'));                                          // 与 json.dump 一致，末尾不带换行
}

void TestCommandTableJson::saveKeepsExtraFields()
{
    QTemporaryDir dir;
    const QString source = dir.filePath(QStringLiteral("commands.json"));
    const QString saved = dir.filePath(QStringLiteral("saved.json"));
    QVERIFY(writeBytes(source, QByteArray(kFixtureTable)));

    CommandTable table;
    QString error;
    QVERIFY(table.load(source, &error));
    QVERIFY(table.save(saved, &error));
    const QByteArray text = readBytes(saved);
    QVERIFY2(text.contains("\"fmt\": \"str\""), text.constData());
}

void TestCommandTableJson::roundTripKeepsRowValues()
{
    QTemporaryDir dir;
    const QString source = dir.filePath(QStringLiteral("commands.json"));
    const QString saved = dir.filePath(QStringLiteral("saved.json"));
    QVERIFY(writeBytes(source, QByteArray(kFixtureTable)));

    CommandTable first;
    QString error;
    QVERIFY(first.load(source, &error));
    QVERIFY(first.save(saved, &error));

    CommandTable second;
    QVERIFY2(second.load(saved, &error), qPrintable(error));
    QCOMPARE(second.count(), first.count());
    for (int index = 0; index < first.count(); ++index)
    {
        CommandRow expected;
        CommandRow actual;
        QVERIFY(first.rowAt(index, &expected));
        QVERIFY(second.rowAt(index, &actual));
        QCOMPARE(actual.label, expected.label);
        QCOMPARE(actual.hex, expected.hex);
        QCOMPARE(actual.data, expected.data);
        QCOMPARE(actual.delayMs, expected.delayMs);
        QCOMPARE(actual.loop, expected.loop);
    }
}

void TestCommandTableJson::seedCopiesTemplateToMissingTarget()
{
    QTemporaryDir dir;
    const QString templatePath = dir.filePath(QStringLiteral("bundled.json"));
    const QString targetPath = dir.filePath(QStringLiteral("commands.json"));
    QVERIFY(writeBytes(templatePath, QByteArray(kFixtureTable)));

    CommandTable table;
    QString error;
    QVERIFY2(table.seedFromTemplate(templatePath, targetPath, &error), qPrintable(error));
    QVERIFY(QFile::exists(targetPath));
    QVERIFY2(table.load(targetPath, &error), qPrintable(error));
    QCOMPARE(table.count(), 2);
}

void TestCommandTableJson::seedSamePathIsNoop()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("commands.json"));
    QVERIFY(writeBytes(path, QByteArray(kFixtureTable)));

    CommandTable table;
    QString error;
    QVERIFY(table.seedFromTemplate(path, path, &error));
    QCOMPARE(readBytes(path), QByteArray(kFixtureTable));
}

void TestCommandTableJson::seedReportsMissingTemplate()
{
    QTemporaryDir dir;
    const QString targetPath = dir.filePath(QStringLiteral("commands.json"));
    CommandTable table;
    QString error;
    QCOMPARE(table.seedFromTemplate(dir.filePath(QStringLiteral("absent.json")), targetPath, &error), false);
    QVERIFY(!error.isEmpty());
    QVERIFY(!QFile::exists(targetPath));
}

void TestCommandTableJson::seedKeepsExistingTarget()
{
    QTemporaryDir dir;
    const QString templatePath = dir.filePath(QStringLiteral("bundled.json"));
    const QString targetPath = dir.filePath(QStringLiteral("commands.json"));
    QVERIFY(writeBytes(templatePath, QByteArray(kFixtureTable)));
    QVERIFY(writeBytes(targetPath, QByteArray("[{\"label\":\"mine\"}]")));

    CommandTable table;
    QString error;
    QVERIFY(table.seedFromTemplate(templatePath, targetPath, &error));
    QCOMPARE(readBytes(targetPath), QByteArray("[{\"label\":\"mine\"}]"));
}

void TestCommandTableJson::setRowReplacesWholeRow()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("commands.json"));
    QVERIFY(writeBytes(path, QByteArray(kFixtureTable)));

    CommandTable table;
    QString error;
    QVERIFY(table.load(path, &error));
    CommandRow row;
    QVERIFY(table.rowAt(0, &row));
    row.data = QStringLiteral("41 54 00 01 01 03 00 00 9A");
    QVERIFY(table.setRow(0, row));

    CommandRow updated;
    QVERIFY(table.rowAt(0, &updated));
    QCOMPARE(updated.data, QStringLiteral("41 54 00 01 01 03 00 00 9A"));
    // 原实现整行替换成五列，fmt 会一起丢掉（疑似缺陷，这里锁住现行为，不擅自修）
    QCOMPARE(table.buildRspSpec().size(), 1);
    QCOMPARE(table.buildRspSpec().at(0).aid, quint16(0x8102));
}

void TestCommandTableJson::appendDefaultRowMatchesBaseline()
{
    CommandTable table;
    table.appendDefaultRow();
    QCOMPARE(table.count(), 1);
    CommandRow row;
    QVERIFY(table.rowAt(0, &row));
    QCOMPARE(row.label, QString());
    QCOMPARE(row.hex, true);
    QCOMPARE(row.data, QString());
    QCOMPARE(row.delayMs, 1000);
    QCOMPARE(row.loop, false);
}

void TestCommandTableJson::removeRowChecksIndex()
{
    CommandTable table;
    table.appendDefaultRow();
    table.appendDefaultRow();
    QCOMPARE(table.removeRow(2), false);
    QCOMPARE(table.removeRow(-1), false);
    QCOMPARE(table.count(), 2);
    QCOMPARE(table.removeRow(0), true);
    QCOMPARE(table.count(), 1);
}

void TestCommandTableJson::commandRowFromFieldsNormalizes()
{
    const CommandRow row = commandRowFromFields(QStringLiteral("备注"), true,
                                                QStringLiteral("  41 54  "),
                                                QStringLiteral("1500"), true);
    QCOMPARE(row.label, QStringLiteral("备注"));
    QCOMPARE(row.data, QStringLiteral("41 54"));
    QCOMPARE(row.delayMs, 1500);
    QCOMPARE(row.loop, true);

    const CommandRow fallback = commandRowFromFields(QString(), false, QString(),
                                                     QStringLiteral("abc"), false);
    QCOMPARE(fallback.delayMs, 1000);
    QCOMPARE(fallback.hex, false);
}

void TestCommandTableJson::delayFromTextFallsBackToDefault()
{
    QCOMPARE(delayMsFromText(QStringLiteral("1500")), 1500);
    QCOMPARE(delayMsFromText(QStringLiteral(" 200 ")), 200);
    QCOMPARE(delayMsFromText(QStringLiteral("-5")), -5);
    QCOMPARE(delayMsFromText(QStringLiteral("")), 1000);
    QCOMPARE(delayMsFromText(QStringLiteral("1.5")), 1000);
    QCOMPARE(delayMsFromText(QStringLiteral("1s")), 1000);
}

void TestCommandTableJson::rspSpecMapsRequestAid()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("commands.json"));
    const QByteArray table =
        "[{\"label\":\"volume\",\"hex\":true,\"data\":\"41 54 00 01 04 01 00 00 9C\","
        "\"delay_ms\":1000,\"loop\":true,\"fmt\":\"u8\"}]";
    QVERIFY(writeBytes(path, table));

    CommandTable commands;
    QString error;
    QVERIFY(commands.load(path, &error));
    const QList<RspSpec> specs = commands.buildRspSpec();
    QCOMPARE(specs.size(), 1);
    QCOMPARE(specs.at(0).aid, quint16(0x8401));
    QCOMPARE(specs.at(0).name, QStringLiteral("volume"));
    QCOMPARE(specs.at(0).fmt, QStringLiteral("u8"));
}

void TestCommandTableJson::rspSpecUsesResponseLabel()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("commands.json"));
    const QByteArray table =
        "[{\"label\":\"set-gain-0\",\"hex\":true,\"data\":\"41 54 00 01 02 04 00 00 9C\","
        "\"delay_ms\":1000,\"loop\":true,\"fmt\":\"status\",\"response_label\":\"gain\"}]";
    QVERIFY(writeBytes(path, table));

    CommandTable commands;
    QString error;
    QVERIFY(commands.load(path, &error));
    const QList<RspSpec> specs = commands.buildRspSpec();
    QCOMPARE(specs.size(), 1);
    QCOMPARE(specs.at(0).aid, quint16(0x8204));
    QCOMPARE(specs.at(0).name, QStringLiteral("gain"));
}

void TestCommandTableJson::rspSpecClearsConflictingName()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("commands.json"));
    // 同一个 0x041E 被两条不同名的命令占用，回包只显示命令字；第三条同名的仍沿用空名字
    const QByteArray table =
        "[{\"label\":\"offset-a\",\"hex\":true,\"data\":\"41 54 00 01 04 1E 00 00 9C\","
        "\"delay_ms\":1000,\"loop\":true,\"fmt\":\"u8\"},"
        "{\"label\":\"offset-b\",\"hex\":true,\"data\":\"41 54 00 01 04 1E 00 00 9C\","
        "\"delay_ms\":1000,\"loop\":true,\"fmt\":\"u8\"},"
        "{\"label\":\"offset-a\",\"hex\":true,\"data\":\"41 54 00 01 04 1E 00 00 9C\","
        "\"delay_ms\":1000,\"loop\":true,\"fmt\":\"u32\"}]";
    QVERIFY(writeBytes(path, table));

    CommandTable commands;
    QString error;
    QVERIFY(commands.load(path, &error));
    const QList<RspSpec> specs = commands.buildRspSpec();
    QCOMPARE(specs.size(), 1);
    QCOMPARE(specs.at(0).aid, quint16(0x841E));
    QCOMPARE(specs.at(0).name, QString());
    QCOMPARE(specs.at(0).fmt, QStringLiteral("u32"));
}

void TestCommandTableJson::rspSpecSkipsRowsWithoutFmt()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("commands.json"));
    const QByteArray table =
        "[{\"label\":\"no-fmt\",\"hex\":true,\"data\":\"41 54 00 01 01 01 00 00 98\"},"
        "{\"label\":\"text\",\"hex\":false,\"data\":\"AT+VER\",\"fmt\":\"str\"},"
        "{\"label\":\"short\",\"hex\":true,\"data\":\"41 54 00 01\",\"fmt\":\"raw\"}]";
    QVERIFY(writeBytes(path, table));

    CommandTable commands;
    QString error;
    QVERIFY(commands.load(path, &error));
    QVERIFY(commands.buildRspSpec().isEmpty());
}

QTEST_GUILESS_MAIN(TestCommandTableJson)

#include "test_command_table_json.moc"
