// 产测页两个测试文件共用的夹具：假串口 + 真实 SerialBus + 真实 FactoryPanel（只被 tests/gui/*.cpp 包含）。
#pragma once

#include <QElapsedTimer>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QMutex>
#include <QMutexLocker>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest>

#include "model/log_buffer.h"
#include "model/settings.h"
#include "pages/serial/FactoryPanel.h"
#include "pages/serial/SerialBus.h"
#include "protocol/at.h"
#include "transport/byte_port.h"

/*
 * 产测页两个单测文件共用的夹具：假串口 + 真实总线 + 真实产测页，不碰硬件。
 * 提供：FakeFactoryPort、AT 帧切分/计数/取负载、日志行查找、Harness（起监视、喂回包、按对象名取控件）。
 * 两个用例文件都包含它，避免把 300 行夹具复制两份。
 */
namespace factorytest
{
/* 假串口：会话在工作线程读写、用例在测试线程喂字节，所以全部字段加锁。 */
class FakeFactoryPort : public transport::BytePort
{
public:
    explicit FakeFactoryPort(QObject *parent = nullptr)
        : transport::BytePort(parent)
    {
    }

    bool openPort(const QString &portName, int baudRate) override
    {
        QMutexLocker locker(&m_lock);
        m_portName = portName;
        m_baudRate = baudRate;
        m_open = true;
        return true;
    }

    void closePort() override
    {
        QMutexLocker locker(&m_lock);
        m_open = false;
    }

    bool isOpen() const override
    {
        QMutexLocker locker(&m_lock);
        return m_open;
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

    /* 喂一段设备字节并通知会话可读。参数：bytes 设备输出。返回：无。 */
    void feed(const QByteArray &bytes)
    {
        {
            QMutexLocker locker(&m_lock);
            m_pending += bytes;
        }
        emit readyRead();
    }

    /* 会话写出的全部字节。参数：无。返回：字节串副本。 */
    QByteArray written() const
    {
        QMutexLocker locker(&m_lock);
        return m_written;
    }

private:
    mutable QMutex m_lock;  /* 保护下面全部字段：读写跨两个线程 */
    QByteArray m_pending;   /* 还没被会话读走的字节 */
    QByteArray m_written;   /* 会话写出的字节 */
    QString m_portName;     /* 打开的端口名 */
    int m_baudRate = 0;     /* 打开的波特率 */
    bool m_open = false;    /* 端口是否打开 */
};

/* 从写出的字节里按帧头切出全部 AT 帧；只按线格式切，字段解析交给 core 的 parseAtFrame。 */
QList<protocol::AtFrame> framesIn(const QByteArray &bytes)
{
    const QByteArray head("\x41\x54\x00\x01", 4);
    QList<protocol::AtFrame> frames;
    int index = bytes.indexOf(head);
    while (index >= 0 && index + 8 <= bytes.size())
    {
        const int payloadLength = (static_cast<unsigned char>(bytes.at(index + 6)) << 8)
                                  | static_cast<unsigned char>(bytes.at(index + 7));
        const int total = 8 + payloadLength + 1;
        /* 业务条件：整帧还没写全，切到这里停手，等下一轮再切。 */
        if (index + total > bytes.size())
        {
            break;
        }
        frames.append(protocol::parseAtFrame(bytes.mid(index, total)));
        index = bytes.indexOf(head, index + total);
    }
    return frames;
}

/* 指定命令字的帧条数。参数：bytes 写出的字节，aid 命令字。返回：条数。 */
int frameCount(const QByteArray &bytes, quint16 aid)
{
    int count = 0;
    for (const protocol::AtFrame &frame : framesIn(bytes))
    {
        if (frame.commandId == aid)
        {
            ++count;
        }
    }
    return count;
}

/* 最后一条指定命令字帧的负载。参数：bytes 写出的字节，aid 命令字。返回：负载，没有该帧返回空。 */
QByteArray lastPayload(const QByteArray &bytes, quint16 aid)
{
    QByteArray payload;
    for (const protocol::AtFrame &frame : framesIn(bytes))
    {
        if (frame.commandId == aid)
        {
            payload = frame.payload;
        }
    }
    return payload;
}

/* 日志缓冲里是否已经有这一行；缓冲要先由视图搬一次才落进存储。 */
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

/* 日志缓冲里是否已经有以 prefix 开头的一行；缓冲要先由视图搬一次才落进存储。 */
bool hasLineStartingWith(joytool::LogBuffer *buffer, const QString &prefix)
{
    buffer->takeVisibleBatch();
    for (int index = 0; index < buffer->totalCount(); ++index)
    {
        if (buffer->lineAt(index).text.startsWith(prefix))
        {
            return true;
        }
    }
    return false;
}

/*
 * 一套测试装置：假串口 + 真实总线 + 真实产测页。
 * 构造时把总线指向假串口并起监视；弹窗关掉、配置文件指向临时目录。
 */
class Harness
{
public:
    Harness()
    {
        m_bus.setPortOverride(&m_port);
        m_bus.startMonitor(QStringLiteral("COM7"), QStringLiteral("115200"), false);
        m_panel.setDialogsEnabled(false);
        m_panel.setConfigFile(m_configFile);
        m_panel.loadConfig();
    }

    /* 等串口真正打开（startMonitor 是异步的）。返回：等到了为真。 */
    bool waitOpen()
    {
        return QTest::qWaitFor([this]() { return m_bus.isOpen(); }, 2000);
    }

    /* 等到端口里出现第 count 条指定命令字的请求帧。返回：等到了为真。 */
    bool waitForFrame(quint16 aid, int count = 1, int timeoutMs = 3000)
    {
        QElapsedTimer clock;
        clock.start();
        while (clock.elapsed() < timeoutMs)
        {
            if (frameCount(m_port.written(), aid) >= count)
            {
                return true;
            }
            QTest::qWait(10);
        }
        return false;
    }

    /* 喂一帧设备回包。参数：aid 回包命令字，payload 负载。返回：无。 */
    void reply(quint16 aid, const QByteArray &payload = QByteArray())
    {
        m_port.feed(protocol::buildAtFrame(aid, payload));
    }

    /* 填好 WiFi 名与密码。参数：ssid/pwd 输入值。返回：无。 */
    void fillWifi(const QString &ssid, const QString &pwd)
    {
        m_panel.findChild<QLineEdit *>(QStringLiteral("factorySsidEdit"))->setText(ssid);
        m_panel.findChild<QLineEdit *>(QStringLiteral("factoryPasswordEdit"))->setText(pwd);
    }

    /* 产测日志全文。返回：文本框内容。 */
    QString logText() const
    {
        return m_panel.findChild<QPlainTextEdit *>(QStringLiteral("factoryLogView"))->toPlainText();
    }

    /* 以下按对象名取控件；用例逐条 QVERIFY 非空。 */
    QPushButton *startButton() const
    {
        return m_panel.findChild<QPushButton *>(QStringLiteral("factoryStartButton"));
    }
    QPushButton *okButton() const
    {
        return m_panel.findChild<QPushButton *>(QStringLiteral("factoryOkButton"));
    }
    QPushButton *ngButton() const
    {
        return m_panel.findChild<QPushButton *>(QStringLiteral("factoryNgButton"));
    }
    QPushButton *resetButton() const
    {
        return m_panel.findChild<QPushButton *>(QStringLiteral("factoryResetButton"));
    }
    QLabel *verdictLabel() const
    {
        return m_panel.findChild<QLabel *>(QStringLiteral("factoryVerdictLabel"));
    }
    QLabel *summaryLabel() const
    {
        return m_panel.findChild<QLabel *>(QStringLiteral("factorySummaryLabel"));
    }
    QLabel *hintLabel() const
    {
        return m_panel.findChild<QLabel *>(QStringLiteral("factoryManualHintLabel"));
    }
    QLabel *stepLabel(const QString &key) const
    {
        return m_panel.findChild<QLabel *>(QStringLiteral("factoryStep_") + key);
    }
    QLabel *stepName(const QString &key) const
    {
        return m_panel.findChild<QLabel *>(QStringLiteral("factoryStepName_") + key);
    }
    QLineEdit *ssidEdit() const
    {
        return m_panel.findChild<QLineEdit *>(QStringLiteral("factorySsidEdit"));
    }
    QLineEdit *pwdEdit() const
    {
        return m_panel.findChild<QLineEdit *>(QStringLiteral("factoryPasswordEdit"));
    }
    QPlainTextEdit *logView() const
    {
        return m_panel.findChild<QPlainTextEdit *>(QStringLiteral("factoryLogView"));
    }
    /* 配置文件路径。返回：临时目录里的 factory_config.json。 */
    const QString &configFile() const
    {
        return m_configFile;
    }
    pages::FactoryPanel &panel()
    {
        return m_panel;
    }
    pages::SerialBus &bus()
    {
        return m_bus;
    }
    FakeFactoryPort &port()
    {
        return m_port;
    }

private:
    FakeFactoryPort m_port;   /* 假串口，活得比总线久 */
    pages::SerialBus m_bus;   /* 真实总线，自带工作线程 */
    QTemporaryDir m_tempDir;  /* 配置文件放临时目录，不污染构建目录 */
    QString m_configFile = m_tempDir.filePath(QStringLiteral("factory_config.json"));
    pages::FactoryPanel m_panel{&m_bus};  /* 被测页面 */
};
}
