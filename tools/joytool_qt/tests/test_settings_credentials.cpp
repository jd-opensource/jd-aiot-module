#include "model/settings.h"

#include <QFile>
#include <QJsonObject>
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

/* 读回整份文件字节，用来核对写出的文本内容。 */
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

class TestSettingsCredentials : public QObject
{
    Q_OBJECT

private slots:
    void loadMissingFileReturnsDefaults();
    void loadMergesSavedOverrides();
    void loadBrokenJsonReturnsDefaults();
    void loadMissingGroupReturnsDefaults();
    void loadKeepsExtraKeys();
    void saveStripsAllFields();
    void saveWritesJoyinsideGroup();
    void roundTripKeepsAllFieldsAndExtras();
};

void TestSettingsCredentials::loadMissingFileReturnsDefaults()
{
    QTemporaryDir dir;
    settings::CloudCredentials credentials;
    QString error;
    const QString path = dir.filePath(QStringLiteral("absent.json"));
    QCOMPARE(settings::loadCredentials(path, &credentials, &error), false);
    QCOMPARE(credentials.accessKeyId, QStringLiteral("bfffdef5c2ea4f05aa175cfd"));
    QCOMPARE(credentials.accessKeySecret, QStringLiteral("a509b775092643eab6a4fb7a791214a7"));
    QCOMPARE(credentials.appId, QStringLiteral("11669"));
    QCOMPARE(credentials.vendorId, QStringLiteral("100294"));
    QCOMPARE(credentials.sn, QStringLiteral("010203040506"));
    QCOMPARE(credentials.botId, QString());
    QCOMPARE(credentials.deviceToken, QString());
    QVERIFY(!error.isEmpty());
}

void TestSettingsCredentials::loadMergesSavedOverrides()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("credentials.json"));
    QVERIFY(writeBytes(path, QByteArray("{\"joyinside\":{\"accessKeyID\":\"mine\",\"botId\":\"abc123\"}}")));

    settings::CloudCredentials credentials;
    QString error;
    QVERIFY2(settings::loadCredentials(path, &credentials, &error), qPrintable(error));
    QCOMPARE(credentials.accessKeyId, QStringLiteral("mine"));
    QCOMPARE(credentials.botId, QStringLiteral("abc123"));
    QCOMPARE(credentials.appId, QStringLiteral("11669"));
}

void TestSettingsCredentials::loadBrokenJsonReturnsDefaults()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("credentials.json"));
    QVERIFY(writeBytes(path, QByteArray("{\"joyinside\":{")));

    settings::CloudCredentials credentials;
    QString error;
    QCOMPARE(settings::loadCredentials(path, &credentials, &error), false);
    QCOMPARE(credentials.appId, QStringLiteral("11669"));
    QVERIFY(!error.isEmpty());
}

void TestSettingsCredentials::loadMissingGroupReturnsDefaults()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("credentials.json"));
    QVERIFY(writeBytes(path, QByteArray("{}")));

    settings::CloudCredentials credentials;
    QString error;
    QVERIFY(settings::loadCredentials(path, &credentials, &error));
    QCOMPARE(credentials.accessKeyId, QStringLiteral("bfffdef5c2ea4f05aa175cfd"));
}

void TestSettingsCredentials::loadKeepsExtraKeys()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("credentials.json"));
    QVERIFY(writeBytes(path, QByteArray("{\"joyinside\":{\"appId\":\"1\",\"extraKey\":\"keep-me\"}}")));

    settings::CloudCredentials credentials;
    QString error;
    QVERIFY(settings::loadCredentials(path, &credentials, &error));
    QCOMPARE(credentials.extraFields.value(QStringLiteral("extraKey")).toString(),
             QStringLiteral("keep-me"));
}

void TestSettingsCredentials::saveStripsAllFields()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("credentials.json"));

    settings::CloudCredentials credentials = settings::defaultCredentials();
    credentials.accessKeyId = QStringLiteral("  ak  ");
    credentials.botId = QStringLiteral(" bot ");
    QString error;
    QVERIFY2(settings::saveCredentials(path, credentials, &error), qPrintable(error));

    settings::CloudCredentials reloaded;
    QVERIFY(settings::loadCredentials(path, &reloaded, &error));
    QCOMPARE(reloaded.accessKeyId, QStringLiteral("ak"));
    QCOMPARE(reloaded.botId, QStringLiteral("bot"));
    QCOMPARE(reloaded.appId, QStringLiteral("11669"));  // 没动过的字段按默认值原样写回
}

void TestSettingsCredentials::saveWritesJoyinsideGroup()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("credentials.json"));

    settings::CloudCredentials credentials = settings::defaultCredentials();
    QString error;
    QVERIFY(settings::saveCredentials(path, credentials, &error));

    const QByteArray text = readBytes(path);
    QVERIFY2(text.startsWith("{\n  \"joyinside\": {\n    \""), text.constData());
    QVERIFY2(text.contains("\"accessKeyID\": \"bfffdef5c2ea4f05aa175cfd\""), text.constData());
    QVERIFY2(text.contains("\"deviceToken\": \"\""), text.constData());
}

void TestSettingsCredentials::roundTripKeepsAllFieldsAndExtras()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("credentials.json"));

    settings::CloudCredentials saved;
    saved.accessKeyId = QStringLiteral("ak-1");
    saved.accessKeySecret = QStringLiteral("sk-1");
    saved.appId = QStringLiteral("20001");
    saved.vendorId = QStringLiteral("30001");
    saved.sn = QStringLiteral("aabbccddeeff");
    saved.botId = QStringLiteral("bot-1");
    saved.deviceToken = QStringLiteral("token-1");
    saved.extraFields.insert(QStringLiteral("note"), QStringLiteral("保留我"));
    QString error;
    QVERIFY(settings::saveCredentials(path, saved, &error));

    settings::CloudCredentials loaded;
    QVERIFY2(settings::loadCredentials(path, &loaded, &error), qPrintable(error));
    QCOMPARE(loaded.accessKeyId, saved.accessKeyId);
    QCOMPARE(loaded.accessKeySecret, saved.accessKeySecret);
    QCOMPARE(loaded.appId, saved.appId);
    QCOMPARE(loaded.vendorId, saved.vendorId);
    QCOMPARE(loaded.sn, saved.sn);
    QCOMPARE(loaded.botId, saved.botId);
    QCOMPARE(loaded.deviceToken, saved.deviceToken);
    QCOMPARE(loaded.extraFields.value(QStringLiteral("note")).toString(), QStringLiteral("保留我"));
}

QTEST_GUILESS_MAIN(TestSettingsCredentials)

#include "test_settings_credentials.moc"
