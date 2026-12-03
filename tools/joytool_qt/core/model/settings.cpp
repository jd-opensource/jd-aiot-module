#include "model/settings.h"

#include "model/command_table.h"

#include <QFile>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonValue>

namespace
{
const char kGroupKey[] = "joyinside";
const char kWifiSsidKey[] = "wifi_ssid";
const char kWifiPasswordKey[] = "wifi_password";
const char kDefaultAccessKeyId[] = "bfffdef5c2ea4f05aa175cfd";
const char kDefaultAccessKeySecret[] = "a509b775092643eab6a4fb7a791214a7";
const char kDefaultAppId[] = "11669";
const char kDefaultVendorId[] = "100294";
const char kDefaultSn[] = "010203040506";

/* 凭据字段表：JSON 键名对应结构体成员，顺序与 cloud_page.py 的输入框一致。 */
struct CredentialField
{
    const char                 *key;     // credentials.json 里的键名
    QString settings::CloudCredentials::*member;  // 结构体里对应的字段
};

const CredentialField kCredentialFields[] =
{
    {"accessKeyID",     &settings::CloudCredentials::accessKeyId    },
    {"accessKeySecret", &settings::CloudCredentials::accessKeySecret},
    {"appId",           &settings::CloudCredentials::appId          },
    {"vendorId",        &settings::CloudCredentials::vendorId       },
    {"sn",              &settings::CloudCredentials::sn             },
    {"botId",           &settings::CloudCredentials::botId          },
    {"deviceToken",     &settings::CloudCredentials::deviceToken    },
};

/* 往可能为空的错误串里写一条原因。 */
void setErrorText(QString *error, const QString &text)
{
    if (error != nullptr)
    {
        *error = text;
    }
}

/* 读一个 JSON 对象文件；缺失、语法错误、顶层不是对象都算失败。 */
bool readJsonObject(const QString &filePath, QJsonObject *root, QString *error)
{
    QFile file(filePath);
    // 业务条件：文件不存在或打不开，读不到配置。
    if (!file.open(QIODevice::ReadOnly))
    {
        setErrorText(error, QStringLiteral("打不开配置文件: ") + filePath);
        return false;
    }
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parseError);
    // 业务条件：JSON 语法错误，或顶层不是对象，按坏文件处理。
    if (parseError.error != QJsonParseError::NoError || !document.isObject())
    {
        setErrorText(error, QStringLiteral("配置文件不是合法 JSON 对象: ") + filePath);
        return false;
    }
    *root = document.object();
    return true;
}

/* 把 JSON 对象写成两空格缩进、中文不转义的文本。 */
bool writeJsonObject(const QString &filePath, const QJsonObject &root, QString *error)
{
    QFile file(filePath);
    // 业务条件：文件打不开（目录只读、路径不存在），报原因给界面。
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        setErrorText(error, QStringLiteral("写不了配置文件: ") + filePath);
        return false;
    }
    const QByteArray text = jsonTextWithTwoSpaceIndent(QJsonDocument(root));
    // 业务条件：写入字节数与内容长度不一致，说明磁盘写出错。
    if (file.write(text) != text.size())
    {
        setErrorText(error, QStringLiteral("配置写入不完整: ") + filePath);
        return false;
    }
    setErrorText(error, QString());
    return true;
}

/* 判断一个键是不是凭据结构体里的七个已知字段。 */
bool isCredentialKey(const QString &key)
{
    for (const CredentialField &field : kCredentialFields)
    {
        // 业务条件：键名与表里某一项相同，就是已知字段。
        if (key == QLatin1String(field.key))
        {
            return true;
        }
    }
    return false;
}

/* 用文件里的值覆盖结构体字段，缺的键保留默认值。 */
void fillCredentialFields(const QJsonObject &saved, settings::CloudCredentials *credentials)
{
    for (const CredentialField &field : kCredentialFields)
    {
        // 业务条件：文件里没有这个键，保留默认值不动。
        if (!saved.contains(QLatin1String(field.key)))
        {
            continue;
        }
        credentials->*field.member = jsonValueToText(saved.value(QLatin1String(field.key)));
    }
}

/* 收集文件里多出的键，保存时原样写回，不至于把它们弄丢。 */
QJsonObject extraFieldsOf(const QJsonObject &saved)
{
    QJsonObject extras;
    for (auto it = saved.constBegin(); it != saved.constEnd(); ++it)
    {
        // 业务条件：这个键不是七个已知字段之一，归入多出的键。
        if (!isCredentialKey(it.key()))
        {
            extras.insert(it.key(), it.value());
        }
    }
    return extras;
}
}

settings::FactoryConfig settings::defaultFactoryConfig()
{
    FactoryConfig config;
    config.wifiSsid = QString();
    config.wifiPassword = QString();
    return config;
}

bool settings::loadFactoryConfig(const QString &filePath, FactoryConfig *config, QString *error)
{
    // 业务条件：调用方没给输出结构，无事可做。
    if (config == nullptr)
    {
        setErrorText(error, QStringLiteral("缺少产测配置输出参数"));
        return false;
    }
    *config = defaultFactoryConfig();
    QJsonObject root;
    // 业务条件：文件缺失或内容坏掉，保持空配置，是否提示由界面决定。
    if (!readJsonObject(filePath, &root, error))
    {
        return false;
    }
    config->wifiSsid = jsonValueToText(root.value(QLatin1String(kWifiSsidKey)));
    config->wifiPassword = jsonValueToText(root.value(QLatin1String(kWifiPasswordKey)));
    setErrorText(error, QString());
    return true;
}

bool settings::saveFactoryConfig(const QString &filePath, const FactoryConfig &config, QString *error)
{
    QJsonObject root;
    root.insert(QLatin1String(kWifiSsidKey), config.wifiSsid.trimmed());
    root.insert(QLatin1String(kWifiPasswordKey), config.wifiPassword);
    return writeJsonObject(filePath, root, error);
}

settings::CloudCredentials settings::defaultCredentials()
{
    CloudCredentials credentials;
    credentials.accessKeyId = QLatin1String(kDefaultAccessKeyId);
    credentials.accessKeySecret = QLatin1String(kDefaultAccessKeySecret);
    credentials.appId = QLatin1String(kDefaultAppId);
    credentials.vendorId = QLatin1String(kDefaultVendorId);
    credentials.sn = QLatin1String(kDefaultSn);
    credentials.botId = QString();
    credentials.deviceToken = QString();
    return credentials;
}

bool settings::loadCredentials(const QString &filePath, CloudCredentials *credentials, QString *error)
{
    // 业务条件：调用方没给输出结构，无事可做。
    if (credentials == nullptr)
    {
        setErrorText(error, QStringLiteral("缺少凭据输出参数"));
        return false;
    }
    *credentials = defaultCredentials();
    QJsonObject root;
    // 业务条件：文件缺失或内容坏掉，整体回退默认值（原实现同样吞掉异常）。
    if (!readJsonObject(filePath, &root, error))
    {
        return false;
    }
    const QJsonValue group = root.value(QLatin1String(kGroupKey));
    // 业务条件：没有 joyinside 分组或分组不是对象，按默认值使用，不算错误。
    if (!group.isObject())
    {
        setErrorText(error, QString());
        return true;
    }
    const QJsonObject saved = group.toObject();
    fillCredentialFields(saved, credentials);
    credentials->extraFields = extraFieldsOf(saved);
    setErrorText(error, QString());
    return true;
}

bool settings::saveCredentials(const QString &filePath, const CloudCredentials &credentials, QString *error)
{
    QJsonObject group = credentials.extraFields;
    for (const CredentialField &field : kCredentialFields)
    {
        group.insert(QLatin1String(field.key), (credentials.*field.member).trimmed());
    }
    QJsonObject root;
    root.insert(QLatin1String(kGroupKey), group);
    return writeJsonObject(filePath, root, error);
}
