#pragma once

// core/model/command_table：串口页发送面板命令表的读写、增删改、ini 导入与回包名映射。
// 对应 Python serial_page.py:3178-3251（文件与保存）、3799-3872（五列与编辑规则）、
// 332-342 与 3210-3241（回包命令字映射）、3980-4015（sscom ini 导入）。
// 只处理数据与文件，不碰界面；一个实例代表整张表，多线程共用时由调用方自己串行。
// 文件路径全部由调用方传入，类里不拼绝对路径。

#include <QByteArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QString>

/* 一条命令，字段与 commands.json 的五列一一对应。 */
struct CommandRow
{
    QString label;      // 备注列
    bool    hex;        // 真表示数据按十六进制发送
    QString data;       // 数据列，十六进制字节或纯文本
    int     delayMs;    // 循环发送间隔，毫秒
    bool    loop;       // 真表示纳入循环发送
};

/* 回包映射项：一个回包命令字在表里只留一项。 */
struct RspSpec
{
    quint16 aid;        // 回包命令字 = 请求命令字 | 0x8000
    QString name;       // 回包名；空表示只显示命令字
    QString fmt;        // 解码类型 str/u8/u16/u32/status/audio_test/raw
};

/* Python json.dump(indent=2) 风格的 JSON 文本：每级两空格、中文不转义、无 BOM。 */
QByteArray jsonTextWithTwoSpaceIndent(const QJsonDocument &document);

/* 把 JSON 值转成界面文本，对应 Python 的 str() 取法。 */
QString jsonValueToText(const QJsonValue &value);

/* 编辑框文本转延时毫秒：非整数或空串回落 1000，对应 _apply_edit 的容错。 */
int delayMsFromText(const QString &text);

/* 按编辑区五个输入拼一条命令：数据去首尾空格，延时非法值回落 1000。 */
CommandRow commandRowFromFields(const QString &label, bool hex, const QString &data,
                                const QString &delayText, bool loop);

class CommandTable
{
public:
    static const int kDefaultDelayMs = 1000;

    int count() const;
    bool rowAt(int index, CommandRow *row) const;
    bool setRow(int index, const CommandRow &row);
    void appendRow(const CommandRow &row);
    void appendDefaultRow();
    bool removeRow(int index);

    bool load(const QString &filePath, QString *error);
    bool save(const QString &filePath, QString *error) const;
    bool seedFromTemplate(const QString &templatePath, const QString &targetPath, QString *error) const;
    int importIni(const QString &filePath, QString *error);

    QList<RspSpec> buildRspSpec() const;

private:
    QList<QJsonObject> m_rows;  // 原始 JSON 行，保留 fmt/response_label 等五列以外的字段
};
