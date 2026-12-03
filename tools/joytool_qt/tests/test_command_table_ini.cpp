#include "model/command_table.h"

#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

namespace
{
/* 往指定路径写一段字节，够用的测试夹具写文件动作。 */
bool writeBytes(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        return false;
    }
    return file.write(bytes) == bytes.size();
}
}

class TestCommandTableIni : public QObject
{
    Q_OBJECT

private slots:
    void importPairsDataAndMetaLines();
    void importSkipsEmptyPayload();
    void importSkipsMalformedLines();
    void importNonNumericDelayFallsBack();
    void importDelayWithSignFallsBack();
    void importAcceptsLeadingSpacesAndCrlf();
    void importHexFlagIgnoresCase();
    void importMissingFileFails();
    void importHighBytesLabelDoesNotAbort();
};

void TestCommandTableIni::importPairsDataAndMetaLines()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("sscom.ini"));
    const QByteArray ini =
        "N1=H,41 54 00 01 01 02 00 00 99\n"
        "N101=,cmd-time,1500\n"
        "N2=A,hello\n"
        "N102=,cmd-text,500\n";
    QVERIFY(writeBytes(path, ini));

    CommandTable table;
    QString error;
    QCOMPARE(table.importIni(path, &error), 2);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(table.count(), 2);

    CommandRow first;
    QVERIFY(table.rowAt(0, &first));
    QCOMPARE(first.label, QStringLiteral("cmd-time"));
    QCOMPARE(first.hex, true);
    QCOMPARE(first.data, QStringLiteral("41 54 00 01 01 02 00 00 99"));
    QCOMPARE(first.delayMs, 1500);
    QCOMPARE(first.loop, true);

    CommandRow second;
    QVERIFY(table.rowAt(1, &second));
    QCOMPARE(second.label, QStringLiteral("cmd-text"));
    QCOMPARE(second.hex, false);
    QCOMPARE(second.data, QStringLiteral("hello"));
    QCOMPARE(second.delayMs, 500);
}

void TestCommandTableIni::importSkipsEmptyPayload()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("empty.ini"));
    QVERIFY(writeBytes(path, QByteArray("N1=H,\nN101=,void,1000\n")));

    CommandTable table;
    QString error;
    QCOMPARE(table.importIni(path, &error), 0);
    QCOMPARE(table.count(), 0);
}

void TestCommandTableIni::importSkipsMalformedLines()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("bad.ini"));
    const QByteArray ini =
        "garbage\n"
        "N=H,41\n"
        "N1\n"
        "Nx=H,41\n"
        "N1=H\n"
        "N101=,only-two\n";
    QVERIFY(writeBytes(path, ini));

    CommandTable table;
    QString error;
    QCOMPARE(table.importIni(path, &error), 0);
    QCOMPARE(table.count(), 0);
}

void TestCommandTableIni::importNonNumericDelayFallsBack()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("delay.ini"));
    QVERIFY(writeBytes(path, QByteArray("N1=H,41 54\nN101=,cmd,abc\n")));

    CommandTable table;
    QString error;
    QCOMPARE(table.importIni(path, &error), 1);
    CommandRow row;
    QVERIFY(table.rowAt(0, &row));
    QCOMPARE(row.delayMs, 1000);
}

void TestCommandTableIni::importDelayWithSignFallsBack()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("sign.ini"));
    QVERIFY(writeBytes(path, QByteArray("N1=H,41 54\nN101=,cmd,+500\n")));

    CommandTable table;
    QString error;
    QCOMPARE(table.importIni(path, &error), 1);
    CommandRow row;
    QVERIFY(table.rowAt(0, &row));
    QCOMPARE(row.delayMs, 1000);
}

void TestCommandTableIni::importAcceptsLeadingSpacesAndCrlf()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("crlf.ini"));
    QVERIFY(writeBytes(path, QByteArray("  N1=H,41 54  \r\n\tN101=,cmd,800\r\n")));

    CommandTable table;
    QString error;
    QCOMPARE(table.importIni(path, &error), 1);
    CommandRow row;
    QVERIFY(table.rowAt(0, &row));
    QCOMPARE(row.data, QStringLiteral("41 54"));
    QCOMPARE(row.label, QStringLiteral("cmd"));
    QCOMPARE(row.delayMs, 800);
}

void TestCommandTableIni::importHexFlagIgnoresCase()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("lower.ini"));
    QVERIFY(writeBytes(path, QByteArray("N1=h,41 54\nN101=,cmd,1000\n")));

    CommandTable table;
    QString error;
    QCOMPARE(table.importIni(path, &error), 1);
    CommandRow row;
    QVERIFY(table.rowAt(0, &row));
    QCOMPARE(row.hex, true);
}

void TestCommandTableIni::importMissingFileFails()
{
    QTemporaryDir dir;
    CommandTable table;
    QString error;
    QCOMPARE(table.importIni(dir.filePath(QStringLiteral("absent.ini")), &error), 0);
    QCOMPARE(table.count(), 0);
    QVERIFY(!error.isEmpty());
}

void TestCommandTableIni::importHighBytesLabelDoesNotAbort()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("gbk.ini"));
    // 标签里放两个非 ASCII 字节：解码方式与 Python 的 gbk 不同也不许中断整份导入
    QByteArray ini("N1=H,41 54 00 01\nN101=,");
    ini.append(QByteArray::fromHex("b6c1"));
    ini.append(",1200\n");
    QVERIFY(writeBytes(path, ini));

    CommandTable table;
    QString error;
    QCOMPARE(table.importIni(path, &error), 1);
    CommandRow row;
    QVERIFY(table.rowAt(0, &row));
    QCOMPARE(row.data, QStringLiteral("41 54 00 01"));
    QCOMPARE(row.delayMs, 1200);
    QVERIFY(!row.label.isEmpty());
}

QTEST_GUILESS_MAIN(TestCommandTableIni)

#include "test_command_table_ini.moc"
