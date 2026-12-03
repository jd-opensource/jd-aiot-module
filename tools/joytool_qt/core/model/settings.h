#pragma once

// core/model/settings：产测 WiFi 配置与云端凭据两组文件的读写规则。
// 对应 Python serial_page.py:4019-4038（factory_config.json）与 joyinside/config.py 全文、
// cloud_page.py:565-575（凭据先去掉首尾空格再保存）。
// 只做文件读写与字段归一化，不碰界面、不拼绝对路径：两组文件路径都由调用方传入。
// 工程根的推算规则在 paths.h，这里不再重复一份。
// 函数之间不共享状态，任何线程都能直接调用。

#include <QJsonObject>
#include <QString>

namespace settings
{
/* 产测 WiFi 配置，落盘文件名 factory_config.json。 */
struct FactoryConfig
{
    QString wifiSsid;      // WiFi 名，保存时去首尾空格
    QString wifiPassword;  // WiFi 密码，保存时保留原值，不去空格
};

/* 云端凭据，落盘文件名 credentials.json，各字段都在 joyinside 分组下。 */
struct CloudCredentials
{
    QString     accessKeyId;      // accessKeyID
    QString     accessKeySecret;  // accessKeySecret
    QString     appId;            // appId
    QString     vendorId;         // vendorId
    QString     sn;               // 设备 SN，空片场景填 MAC
    QString     botId;            // device/register 回包自动填
    QString     deviceToken;      // XIOT 派生令牌，纯 JOYINSIDE 场景留空
    QJsonObject extraFields;      // 文件里多出的键，保存时原样写回
};

/* 空的产测配置：文件名与密码都是空串，对应首次运行没有配置文件的状态。 */
FactoryConfig defaultFactoryConfig();

/* 读产测配置；文件缺失或内容坏掉返回假，config 回退为空配置。 */
bool loadFactoryConfig(const QString &filePath, FactoryConfig *config, QString *error);

/* 写产测配置：WiFi 名去首尾空格，密码保留原值。 */
bool saveFactoryConfig(const QString &filePath, const FactoryConfig &config, QString *error);

/* 内置凭据默认值，来自 config.py 的 DEFAULTS（产品身份由固件内置值给出）。 */
CloudCredentials defaultCredentials();

/* 读凭据；文件缺失、解析失败或没有 joyinside 分组时回退默认值并返回假。 */
bool loadCredentials(const QString &filePath, CloudCredentials *credentials, QString *error);

/* 写凭据：七个字段一律先去掉首尾空格，extraFields 原样写回。 */
bool saveCredentials(const QString &filePath, const CloudCredentials &credentials, QString *error);
}
