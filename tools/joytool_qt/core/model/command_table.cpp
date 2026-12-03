#include "model/command_table.h"

#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonParseError>
#include <QRegularExpression>
#include <QStringList>
#include <QVariant>

#include <algorithm>

namespace
{
const char kLabelKey[] = "label";
const char kHexKey[] = "hex";
const char kDataKey[] = "data";
const char kDelayKey[] = "delay_ms";
const char kLoopKey[] = "loop";
const char kFmtKey[] = "fmt";
const char kResponseLabelKey[] = "response_label";
const char kAtFrameHeader[] = "AT\x00\x01";
const int kAtFrameHeaderSize = 8;  // 请求命令字取字节 [4]、[5]，整帧至少 8 字节
const quint16 kResponseAidBit = 0x8000;
const int kIniMetaBase = 100;      // sscom ini 里 N101 起的行是备注/延时，减 100 与 N1 起的数据行配对

/* ini 的备注行：N101 起的行后半段，含命令名与延时原文。 */
struct IniMeta
{
    QString label;      // 命令名（备注列）
    QString delayText;  // 延时原文，未必是数字
};

/* ini 的数据行：N100 及以前的行，含 HEX 开关与数据列。 */
struct IniData
{
    bool    hex;      // 首字段是 H 表示按十六进制发送
    QString payload;  // 数据列原文，已去首尾空格
};

/* 往可能为空的错误串里写一条原因，供界面决定要不要提示。 */
void setErrorText(QString *error, const QString &text)
{
    if (error != nullptr)
    {
        *error = text;
    }
}

/* 按 Python 真假规则取布尔值：值为假、0、空串、null 判假，缺键时用调用方给的默认值。 */
bool jsonTruthy(const QJsonValue &value, bool defaultWhenMissing)
{
    // 业务条件：键不存在，用调用方给的缺省值（hex/loop 缺省都是真）。
    if (value.isUndefined())
    {
        return defaultWhenMissing;
    }
    if (value.isBool())
    {
        return value.toBool();
    }
    if (value.isDouble())
    {
        return value.toDouble() != 0.0;
    }
    if (value.isString())
    {
        return !value.toString().isEmpty();
    }
    return false;  // null、空数组、空对象在 Python 里也判假
}

/* 取整数字段：不是数字时用默认值，避免把字符串 "500" 猜成 500。 */
int jsonIntOf(const QJsonValue &value, int defaultWhenMissing)
{
    // 业务条件：字段不是 JSON 数字（缺失、字符串、布尔），按默认值处理。
    if (!value.isDouble())
    {
        return defaultWhenMissing;
    }
    const double number = value.toDouble();
    // 业务条件：超出 int 表示范围，取整会溢出，按默认值处理。
    if (number < -2147483648.0 || number > 2147483647.0)
    {
        return defaultWhenMissing;
    }
    return static_cast<int>(number);
}

/* 把十六进制数据列解析成字节：先去掉空白与逗号，位数必须是偶数且全为十六进制字符。 */
bool parseHexBytes(const QString &data, QByteArray *bytes)
{
    static const QRegularExpression separators(QStringLiteral("[\\s,]+"));
    static const QRegularExpression hexPattern(QStringLiteral("^[0-9A-Fa-f]+$"));
    QString compact = data;
    compact.remove(separators);
    // 业务条件：空数据或位数为奇数，Python 侧同样抛 ValueError，这里直接判失败。
    if (compact.isEmpty() || compact.size() % 2 != 0)
    {
        return false;
    }
    // 业务条件：出现非十六进制字符，无法解析成字节。
    if (!hexPattern.match(compact).hasMatch())
    {
        return false;
    }
    *bytes = QByteArray::fromHex(compact.toLatin1());
    return true;
}

/* 从一条发送命令的数据里取请求命令字（AT 帧字节 [4]、[5]），不是 AT 帧返回假。 */
bool requestAidOf(const QString &data, bool isHex, quint16 *aid)
{
    // 业务条件：纯文本命令不是 AT 帧，没有请求命令字。
    if (!isHex)
    {
        return false;
    }
    QByteArray bytes;
    // 业务条件：数据解析不出字节，无从取命令字。
    if (!parseHexBytes(data, &bytes))
    {
        return false;
    }
    // 业务条件：帧长不够 8 字节或帧头不是 "AT\0\1"，不是本工具认的 AT 帧。
    if (bytes.size() < kAtFrameHeaderSize || !bytes.startsWith(QByteArray(kAtFrameHeader, 4)))
    {
        return false;
    }
    *aid = static_cast<quint16>((static_cast<quint8>(bytes.at(4)) << 8) | static_cast<quint8>(bytes.at(5)));
    return true;
}

/* 拼出单条命令的回包映射项，不参与映射的命令返回假。 */
bool rspItemOfRow(const QJsonObject &object, RspSpec *item)
{
    const QString fmt = jsonValueToText(object.value(QLatin1String(kFmtKey)));
    // 业务条件：命令没声明解码类型，不需要解析它的回包。
    if (fmt.isEmpty())
    {
        return false;
    }
    const QString data = jsonValueToText(object.value(QLatin1String(kDataKey)));
    const bool isHex = jsonTruthy(object.value(QLatin1String(kHexKey)), true);
    quint16 requestAid = 0;
    // 业务条件：数据解析不出请求命令字，无法对应回包。
    if (!requestAidOf(data, isHex, &requestAid))
    {
        return false;
    }
    const bool hasOwnName = object.contains(QLatin1String(kResponseLabelKey));
    const QString name = jsonValueToText(object.value(hasOwnName ? QLatin1String(kResponseLabelKey)
                                                                : QLatin1String(kLabelKey)));
    *item = RspSpec{static_cast<quint16>(requestAid | kResponseAidBit), name, fmt};
    return true;
}

/* 把回包映射项放进结果表：命令字已存在且名称不同时只留命令字。 */
void upsertRspSpec(QList<RspSpec> *specs, const RspSpec &item)
{
    for (RspSpec &existing : *specs)
    {
        // 业务条件：这个回包命令字已经被别的命令占用。
        if (existing.aid != item.aid)
        {
            continue;
        }
        // 业务条件：同名命令仍可沿用名字；名字互相冲突时清空，回包行只显示命令字。
        if (existing.name != item.name)
        {
            existing.name.clear();
        }
        existing.fmt = item.fmt;
        return;
    }
    specs->append(item);
}

/* 取一条原始行的缺省补齐副本，写回文件时五个必备字段一个不少。 */
QJsonObject filledRowObject(const QJsonObject &row)
{
    QJsonObject filled = row;
    filled.insert(QLatin1String(kLabelKey), jsonValueToText(row.value(QLatin1String(kLabelKey))));
    filled.insert(QLatin1String(kHexKey), jsonTruthy(row.value(QLatin1String(kHexKey)), true));
    filled.insert(QLatin1String(kDataKey), jsonValueToText(row.value(QLatin1String(kDataKey))));
    filled.insert(QLatin1String(kLoopKey), jsonTruthy(row.value(QLatin1String(kLoopKey)), true));
    const int delay = jsonIntOf(row.value(QLatin1String(kDelayKey)), CommandTable::kDefaultDelayMs);
    filled.insert(QLatin1String(kDelayKey), delay);
    return filled;
}

/* 整表转 JSON 数组，字段顺序由 QJsonObject 按键名排序，与 Python 的插入顺序不同。 */
QJsonArray rowsAsJsonArray(const QList<QJsonObject> &rows)
{
    QJsonArray array;
    for (const QJsonObject &row : rows)
    {
        array.append(filledRowObject(row));
    }
    return array;
}

/* 读入整份 ini 文本：原实现按 gbk 解码，Qt6 QtCore 不带 GBK 表，改按本机 ANSI 代码页解。 */
bool readIniText(const QString &filePath, QString *text, QString *error)
{
    QFile file(filePath);
    // 业务条件：文件不存在或没有读权限，直接报原因。
    if (!file.open(QIODevice::ReadOnly))
    {
        setErrorText(error, QStringLiteral("打不开 ini 文件: ") + filePath);
        return false;
    }
    *text = QString::fromLocal8Bit(file.readAll());
    return true;
}

/* 判断一串文本是不是纯数字，对应 Python 的 str.isdigit()。 */
bool isDigitsOnly(const QString &text)
{
    // 业务条件：空串不算纯数字。
    if (text.isEmpty())
    {
        return false;
    }
    for (const QChar symbol : text)
    {
        // 业务条件：出现任意非数字字符（含正负号、小数点）即判否。
        if (!symbol.isDigit())
        {
            return false;
        }
    }
    return true;
}

/* 取 ini 延时：不是纯数字时回落默认 1000，对应原实现的 isdigit 判断。 */
int iniDelayOf(const QString &delayText)
{
    // 业务条件：延时列不是纯数字，按默认 1000 处理。
    if (!isDigitsOnly(delayText))
    {
        return CommandTable::kDefaultDelayMs;
    }
    bool ok = false;
    const int delay = delayText.toInt(&ok);
    return ok ? delay : CommandTable::kDefaultDelayMs;
}

/* 解析 ini 的备注行：三段逗号分隔，第二段是命令名，第三段是延时。 */
void parseIniMetaLine(int number, const QString &rest, QHash<int, IniMeta> *metas)
{
    const QStringList parts = rest.split(QLatin1Char(','), Qt::KeepEmptyParts);
    // 业务条件：逗号不够两段，凑不出命令名与延时，按非法行丢弃。
    if (parts.size() < 3)
    {
        return;
    }
    metas->insert(number - kIniMetaBase, IniMeta{parts.at(1).trimmed(), parts.at(2).trimmed()});
}

/* 解析 ini 的数据行：两段逗号分隔，第一段是 HEX 开关，第二段是数据。 */
void parseIniDataLine(int number, const QString &rest, QHash<int, IniData> *datas)
{
    const QStringList parts = rest.split(QLatin1Char(','), Qt::KeepEmptyParts);
    // 业务条件：没有逗号分隔出数据段，按非法行丢弃。
    if (parts.size() < 2)
    {
        return;
    }
    const bool isHex = parts.at(0).trimmed().compare(QStringLiteral("H"), Qt::CaseInsensitive) == 0;
    datas->insert(number, IniData{isHex, parts.at(1).trimmed()});
}

/* 解析一行 "N<行号>=<内容>"，行号超过 100 的进备注表，其余进数据表。 */
void parseIniLine(const QString &line, QHash<int, IniMeta> *metas, QHash<int, IniData> *datas)
{
    static const QRegularExpression pattern(QStringLiteral("^N(\\d+)=(.*)$"));
    const QRegularExpressionMatch match = pattern.match(line);
    // 业务条件：这一行不是 "N数字=" 开头，与命令无关，直接跳过。
    if (!match.hasMatch())
    {
        return;
    }
    bool ok = false;
    const int number = match.captured(1).toInt(&ok);
    // 业务条件：行号大到 int 装不下，按非法行丢弃。
    if (!ok)
    {
        return;
    }
    // 业务条件：行号大于 100 的是备注行，否则是数据行。
    if (number > kIniMetaBase)
    {
        parseIniMetaLine(number, match.captured(2), metas);
        return;
    }
    parseIniDataLine(number, match.captured(2), datas);
}

/* 取备注行与数据行都存在的配对行号，按行号升序，对应原实现的 sorted(set(meta)&set(data))。 */
QList<int> matchingIndexes(const QHash<int, IniMeta> &metas, const QHash<int, IniData> &datas)
{
    QList<int> indexes;
    for (const int index : metas.keys())
    {
        // 业务条件：该行号只有备注没有数据，跳过。
        if (datas.contains(index))
        {
            indexes.append(index);
        }
    }
    std::sort(indexes.begin(), indexes.end());
    return indexes;
}

/* 把一对 ini 行追加成一条命令，循环开关固定为真（原实现如此）。 */
void appendImportedRow(CommandTable *table, const IniMeta &meta, const IniData &data)
{
    CommandRow row;
    row.label = meta.label;
    row.hex = data.hex;
    row.data = data.payload;
    row.delayMs = iniDelayOf(meta.delayText);
    row.loop = true;
    table->appendRow(row);
}
}

QByteArray jsonTextWithTwoSpaceIndent(const QJsonDocument &document)
{
    const QByteArray indented = document.toJson(QJsonDocument::Indented);
    const QList<QByteArray> lines = indented.split('\n');
    QByteArray text;
    for (const QByteArray &line : lines)
    {
        int spaces = 0;
        while (spaces < line.size() && line.at(spaces) == ' ')
        {
            ++spaces;
        }
        text.append(QByteArray(spaces / 2, ' '));  // Qt 每级 4 空格，Python 每级 2 空格
        text.append(line.mid(spaces));
        text.append('\n');
    }
    // Qt 的缩进输出末尾带换行，json.dump 不带，这里去掉多余的行尾换行
    while (text.endsWith('\n'))
    {
        text.chop(1);
    }
    return text;
}

QString jsonValueToText(const QJsonValue &value)
{
    // 业务条件：键缺失或值为 null，按空串处理，对应原实现取不到值时显示空。
    if (value.isUndefined() || value.isNull())
    {
        return QString();
    }
    // 业务条件：字符串原样返回，其它类型走 Qt 的文本化（数字 1000 -> "1000"）。
    if (!value.isString())
    {
        return value.toVariant().toString();
    }
    return value.toString();
}

int delayMsFromText(const QString &text)
{
    bool ok = false;
    // 原实现用 int() 转换：前后空白由 int 自己吞掉，负号也接受，这里保持同一口径。
    const int delay = text.trimmed().toInt(&ok);
    // 业务条件：编辑框里不是整数（空串、字母、小数）时回落默认 1000。
    if (!ok)
    {
        return CommandTable::kDefaultDelayMs;
    }
    return delay;
}

CommandRow commandRowFromFields(const QString &label, bool hex, const QString &data,
                               const QString &delayText, bool loop)
{
    CommandRow row;
    row.label = label;
    row.hex = hex;
    row.data = data.trimmed();  // 原实现在写回时去掉数据首尾空格
    row.delayMs = delayMsFromText(delayText);
    row.loop = loop;
    return row;
}

int CommandTable::count() const
{
    return m_rows.size();
}

bool CommandTable::rowAt(int index, CommandRow *row) const
{
    // 业务条件：索引越界或没给输出指针，取不到行。
    if (row == nullptr || index < 0 || index >= m_rows.size())
    {
        return false;
    }
    const QJsonObject object = m_rows.at(index);
    row->label = jsonValueToText(object.value(QLatin1String(kLabelKey)));
    row->hex = jsonTruthy(object.value(QLatin1String(kHexKey)), true);
    row->data = jsonValueToText(object.value(QLatin1String(kDataKey)));
    row->delayMs = jsonIntOf(object.value(QLatin1String(kDelayKey)), kDefaultDelayMs);
    row->loop = jsonTruthy(object.value(QLatin1String(kLoopKey)), true);
    return true;
}

bool CommandTable::setRow(int index, const CommandRow &row)
{
    // 业务条件：索引越界，没这一行可改。
    if (index < 0 || index >= m_rows.size())
    {
        return false;
    }
    // 原实现整行替换成五列，fmt/response_label 等表外字段会一起丢掉（疑似缺陷，保留原行为）
    QJsonObject object;
    object.insert(QLatin1String(kLabelKey), row.label);
    object.insert(QLatin1String(kHexKey), row.hex);
    object.insert(QLatin1String(kDataKey), row.data);
    object.insert(QLatin1String(kDelayKey), row.delayMs);
    object.insert(QLatin1String(kLoopKey), row.loop);
    m_rows[index] = object;
    return true;
}

void CommandTable::appendRow(const CommandRow &row)
{
    m_rows.append(filledRowObject(QJsonObject{}));
    setRow(m_rows.size() - 1, row);
}

void CommandTable::appendDefaultRow()
{
    CommandRow row;
    row.label = QString();
    row.hex = true;
    row.data = QString();
    row.delayMs = kDefaultDelayMs;
    row.loop = false;
    appendRow(row);
}

bool CommandTable::removeRow(int index)
{
    // 业务条件：索引越界，没这一行可删。
    if (index < 0 || index >= m_rows.size())
    {
        return false;
    }
    m_rows.removeAt(index);
    return true;
}

bool CommandTable::load(const QString &filePath, QString *error)
{
    m_rows.clear();
    QFile file(filePath);
    // 业务条件：文件不存在或打不开，表清空并报原因（是否播种由调用方决定）。
    if (!file.open(QIODevice::ReadOnly))
    {
        setErrorText(error, QStringLiteral("打不开命令表文件: ") + filePath);
        return false;
    }
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parseError);
    // 业务条件：JSON 语法错误，或顶层不是数组（原实现同样当作空表）。
    if (parseError.error != QJsonParseError::NoError || !document.isArray())
    {
        setErrorText(error, QStringLiteral("命令表不是合法 JSON 数组: ") + filePath);
        return false;
    }
    for (const QJsonValue &value : document.array())
    {
        // 业务条件：数组元素不是对象（原实现会直接抛异常），这里跳过该元素。
        if (value.isObject())
        {
            m_rows.append(value.toObject());
        }
    }
    setErrorText(error, QString());
    return true;
}

bool CommandTable::save(const QString &filePath, QString *error) const
{
    QFile file(filePath);
    // 业务条件：文件打不开（目录只读、路径不存在），报原因给界面。
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        setErrorText(error, QStringLiteral("写不了命令表文件: ") + filePath);
        return false;
    }
    const QByteArray text = jsonTextWithTwoSpaceIndent(QJsonDocument(rowsAsJsonArray(m_rows)));
    // 业务条件：写入字节数与内容长度不一致，说明磁盘写出错或被截断。
    if (file.write(text) != text.size())
    {
        setErrorText(error, QStringLiteral("命令表写入不完整: ") + filePath);
        return false;
    }
    setErrorText(error, QString());
    return true;
}

bool CommandTable::seedFromTemplate(const QString &templatePath, const QString &targetPath,
                                   QString *error) const
{
    // 业务条件：模板与目标是同一个文件（源码运行场景），不需要播种。
    if (QFileInfo(templatePath).absoluteFilePath() == QFileInfo(targetPath).absoluteFilePath())
    {
        setErrorText(error, QString());
        return true;
    }
    // 业务条件：打包进程序的初始版本不存在，无法播种。
    if (!QFileInfo::exists(templatePath))
    {
        setErrorText(error, QStringLiteral("命令表模板不存在: ") + templatePath);
        return false;
    }
    // 业务条件：目标文件已存在，保留用户改过的内容，不覆盖。
    if (QFileInfo::exists(targetPath))
    {
        setErrorText(error, QString());
        return true;
    }
    // 业务条件：复制失败（目录不可写、磁盘满），报原因。
    if (!QFile::copy(templatePath, targetPath))
    {
        setErrorText(error, QStringLiteral("命令表播种失败: ") + targetPath);
        return false;
    }
    setErrorText(error, QString());
    return true;
}

int CommandTable::importIni(const QString &filePath, QString *error)
{
    QString text;
    // 业务条件：ini 文件读不进来，导入 0 条并带出原因。
    if (!readIniText(filePath, &text, error))
    {
        return 0;
    }
    QHash<int, IniMeta> metas;
    QHash<int, IniData> datas;
    for (const QString &line : text.split(QLatin1Char('\n')))
    {
        parseIniLine(line.trimmed(), &metas, &datas);
    }
    int imported = 0;
    for (const int index : matchingIndexes(metas, datas))
    {
        // 业务条件：数据列为空的行不导入，对应原实现的 payload.strip() 判断。
        if (datas.value(index).payload.isEmpty())
        {
            continue;
        }
        appendImportedRow(this, metas.value(index), datas.value(index));
        ++imported;
    }
    setErrorText(error, QString());
    return imported;
}

QList<RspSpec> CommandTable::buildRspSpec() const
{
    QList<RspSpec> specs;
    for (const QJsonObject &object : m_rows)
    {
        RspSpec item{0, QString(), QString()};
        // 业务条件：这条命令不参与回包映射，跳过。
        if (rspItemOfRow(object, &item))
        {
            upsertRspSpec(&specs, item);
        }
    }
    return specs;
}
