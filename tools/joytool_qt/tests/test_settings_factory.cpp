#include "model/settings.h"

#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

namespace
{
/* 往指定路径写一段字节，测试夹具与核对读回都用它。 */
bool writeBytes(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        return false;
    }
    return file.write(bytes) == bytes.size();
}

/* 读回整份文件字节，用来核对写出的文本内容与格式。 */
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

class TestSettingsFactory : public QObject
{
    Q_OBJECT

private slots:
    void loadMissingFileFallsBackEmpty();
    void loadKeepsRawValuesWithoutStrip();
    void loadMissingPasswordKeyGivesEmpty();
    void loadBrokenJsonFallsBackEmpty();
    void saveStripsSsidKeepsPassword();
    void saveWritesTwoSpaceIndentAndRawChinese();
    void roundTripKeepsFactoryValues();
};

void TestSettingsFactory::loadMissingFileFallsBackEmpty()
{
    QTemporaryDir dir;
    settings::FactoryConfig config;
    config.wifiSsid = QStringLiteral("stale");
    QString error;
    const QString path = dir.filePath(QStringLiteral("absent.json"));
    QCOMPARE(settings::loadFactoryConfig(path, &config, &error), false);
    QCOMPARE(config.wifiSsid, QString());
    QCOMPARE(config.wifiPassword, QString());
    QVERIFY(!error.isEmpty());
}

void TestSettingsFactory::loadKeepsRawValuesWithoutStrip()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("factory_config.json"));
    QVERIFY(writeBytes(path, QByteArray("{\"wifi_ssid\":\" ap \",\"wifi_password\":\" p \"}")));

    settings::FactoryConfig config;
    QString error;
    QVERIFY2(settings::loadFactoryConfig(path, &config, &error), qPrintable(error));
    QCOMPARE(config.wifiSsid, QStringLiteral(" ap "));        // 读取不 strip
    QCOMPARE(config.wifiPassword, QStringLiteral(" p "));
}

void TestSettingsFactory::loadMissingPasswordKeyGivesEmpty()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("factory_config.json"));
    QVERIFY(writeBytes(path, QByteArray("{\"wifi_ssid\":\"ap\"}")));

    settings::FactoryConfig config;
    QString error;
    QVERIFY(settings::loadFactoryConfig(path, &config, &error));
    QCOMPARE(config.wifiSsid, QStringLiteral("ap"));
    QCOMPARE(config.wifiPassword, QString());
}

void TestSettingsFactory::loadBrokenJsonFallsBackEmpty()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("factory_config.json"));
    QVERIFY(writeBytes(path, QByteArray("{\"wifi_ssid\":")));

    settings::FactoryConfig config;
    config.wifiSsid = QStringLiteral("stale");
    QString error;
    QCOMPARE(settings::loadFactoryConfig(path, &config, &error), false);
    QCOMPARE(config.wifiSsid, QString());
    QVERIFY(!error.isEmpty());
}

void TestSettingsFactory::saveStripsSsidKeepsPassword()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("factory_config.json"));

    settings::FactoryConfig config;
    config.wifiSsid = QStringLiteral("  ap  ");
    config.wifiPassword = QStringLiteral(" p w ");
    QString error;
    QVERIFY2(settings::saveFactoryConfig(path, config, &error), qPrintable(error));

    settings::FactoryConfig reloaded;
    QVERIFY(settings::loadFactoryConfig(path, &reloaded, &error));
    QCOMPARE(reloaded.wifiSsid, QStringLiteral("ap"));
    QCOMPARE(reloaded.wifiPassword, QStringLiteral(" p w "));
}

void TestSettingsFactory::saveWritesTwoSpaceIndentAndRawChinese()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("factory_config.json"));

    settings::FactoryConfig config;
    config.wifiSsid = QStringLiteral("中文名");
    config.wifiPassword = QStringLiteral("pw");
    QString error;
    QVERIFY(settings::saveFactoryConfig(path, config, &error));

    const QByteArray text = readBytes(path);
    QVERIFY(!text.startsWith("\xEF\xBB\xBF"));
    QVERIFY2(text.startsWith("{\n  \"wifi_"), text.constData());
    QVERIFY2(text.contains(QStringLiteral("中文名").toUtf8()), text.constData());
    QVERIFY2(text.contains("\"wifi_password\": \"pw\""), text.constData());
}

void TestSettingsFactory::roundTripKeepsFactoryValues()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("factory_config.json"));

    settings::FactoryConfig saved;
    saved.wifiSsid = QStringLiteral("JT-WiFi");
    saved.wifiPassword = QStringLiteral(" pass word ");
    QString error;
    QVERIFY(settings::saveFactoryConfig(path, saved, &error));

    settings::FactoryConfig loaded;
    QVERIFY(settings::loadFactoryConfig(path, &loaded, &error));
    QCOMPARE(loaded.wifiSsid, saved.wifiSsid);
    QCOMPARE(loaded.wifiPassword, saved.wifiPassword);
}

QTEST_GUILESS_MAIN(TestSettingsFactory)

#include "test_settings_factory.moc"
