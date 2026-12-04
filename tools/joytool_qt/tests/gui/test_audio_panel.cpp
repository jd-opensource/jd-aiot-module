#include <QColor>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QHostAddress>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMutex>
#include <QMutexLocker>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSet>
#include <QSignalSpy>
#include <QSlider>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QWheelEvent>
#include <QtTest>

#include <cstring>

#include "model/wav.h"
#include "pages/serial/AudioPanel.h"
#include "pages/serial/AudioRecordController.h"
#include "pages/serial/SerialBus.h"
#include "protocol/at.h"
#include "transport/byte_port.h"
#include "transport/ws_transport.h"
#include "widgets/theme.h"

/*
 * 音频页单测（offscreen）：用假串口驱动真实 SerialBus，用假 WsTransport 顶替设备 WS。
 * 覆盖：音量/增益/灵敏度/曲线四类负载组包、曲线点位换算、设备回包映射到只读文本，
 *       以及「进入→configure→开始→PCM 落盘→停止」整条录音链路。
 * 基线：FB-291、FB-293、FB-295..298、FB-314..317、FB-323、FB-327..330、FB-333..336、FB-347..351。
 */
namespace
{
/* 假串口：与 test_serial_bus 同一写法，读写加锁，测试线程喂字节。 */
class FakeBytePort : public transport::BytePort
{
public:
    explicit FakeBytePort(QObject *parent = nullptr)
        : transport::BytePort(parent)
    {
    }

    bool openPort(const QString &portName, int baudRate) override
    {
        Q_UNUSED(portName)
        Q_UNUSED(baudRate)
        QMutexLocker locker(&m_lock);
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
        Q_UNUSED(high)
    }

    void setRts(bool high) override
    {
        Q_UNUSED(high)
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
    mutable QMutex m_lock; /* 保护下面两个字段：会话在工作线程读写 */
    QByteArray m_pending;  /* 还没被会话读走的字节 */
    QByteArray m_written;  /* 会话写出的字节 */
    bool m_open = false;   /* 端口是否打开 */
};

/* 假设备 WS：记录 URL 与发出的文本，测试用 simulateXxx 触发对端事件。 */
class FakeWsTransport : public transport::WsTransport
{
public:
    explicit FakeWsTransport(QObject *parent = nullptr)
        : transport::WsTransport(parent)
    {
    }

    void openUrl(const QUrl &url) override
    {
        m_url = url.toString();
        m_open = true;
    }

    void closeSocket() override
    {
        m_open = false;
    }

    bool isSocketOpen() const override
    {
        return m_open;
    }

    bool sendText(const QString &text) override
    {
        m_sent.append(text);
        return m_open;
    }

    void sendPing() override
    {
    }

    /* 对端建链成功。参数：无。返回：无。 */
    void simulateOpened()
    {
        emit opened();
    }

    /* 对端发来一条文本帧。参数：text 原文。返回：无。 */
    void simulateText(const QString &text)
    {
        emit textReceived(text);
    }

    /* 对端发来一条二进制帧。参数：data 帧内容。返回：无。 */
    void simulateBinary(const QByteArray &data)
    {
        emit binaryReceived(data);
    }

    /* 最近一次建链地址。参数：无。返回：URL 文本。 */
    QString url() const
    {
        return m_url;
    }

    /* 发出去的文本帧列表。参数：无。返回：列表副本。 */
    QStringList sent() const
    {
        return m_sent;
    }

private:
    QString m_url;      /* 最近一次建链地址 */
    QStringList m_sent; /* 发出的文本帧 */
    bool m_open = false; /* 链路是否开着 */
};

/* 在写出的字节流里找出指定命令字的全部负载。参数：stream 字节流，commandId 命令字。返回：负载列表。 */
QList<QByteArray> framesFor(const QByteArray &stream, quint16 commandId)
{
    const QByteArray magic = QByteArray::fromHex("41540001");
    QList<QByteArray> payloads;
    int index = stream.indexOf(magic);
    while (index >= 0 && index + 9 <= stream.size())
    {
        const quint16 command = quint16((quint8(stream.at(index + 4)) << 8)
                                        | quint8(stream.at(index + 5)));
        const int length = (quint8(stream.at(index + 6)) << 8) | quint8(stream.at(index + 7));
        if (index + 9 + length > stream.size())
        {
            break;
        }
        if (command == commandId)
        {
            payloads.append(stream.mid(index + 8, length));
        }
        index = stream.indexOf(magic, index + 9 + length);
    }
    return payloads;
}

/* 按大端追加 1~4 字节原始位模式，用来构造期望负载。 */
void appendBigEndian(QByteArray *out, quint32 raw, int byteCount)
{
    for (int shift = (byteCount - 1) * 8; shift >= 0; shift -= 8)
    {
        out->append(char((raw >> shift) & 0xFF));
    }
}

/* 按大端追加 float 位模式。 */
void appendBigEndianFloat(QByteArray *out, float value)
{
    quint32 raw = 0;
    std::memcpy(&raw, &value, sizeof(raw));
    appendBigEndian(out, raw, 4);
}

/* 期望的 0x0204 负载：两个浮点增益 + RMS 默认 + 曲线类型与参数。 */
QByteArray expectedVoiceParam(float mic, float aec, int curveType, const QList<int> &params)
{
    QByteArray out;
    appendBigEndianFloat(&out, mic);
    appendBigEndianFloat(&out, aec);
    appendBigEndian(&out, 1, 1);
    appendBigEndian(&out, quint32(120900), 4);
    appendBigEndian(&out, quint32(qint64(-168956)), 4);
    appendBigEndian(&out, 0, 4);
    appendBigEndian(&out, quint32(curveType), 1);
    for (int value : params)
    {
        appendBigEndian(&out, quint32(value), 4);
    }
    return out;
}

/* 起监视：端口打开后写操作才会真正走会话。 */
bool startBus(FakeBytePort *port, pages::SerialBus *bus)
{
    bus->setPortOverride(port);
    if (!bus->startMonitor(QStringLiteral("COM7"), QStringLiteral("115200"), false))
    {
        return false;
    }
    return QTest::qWaitFor([bus]() { return bus->isOpen(); }, 2000);
}

/* 对最后一条 WS 命令按 request_id 回一条响应。参数：ws 假链路，ok 是否成功。返回：无。 */
void respondToLastCommand(FakeWsTransport *ws, bool ok)
{
    const QJsonDocument request = QJsonDocument::fromJson(ws->sent().last().toUtf8());
    const QJsonObject object = request.object();
    const QJsonObject response{{QStringLiteral("type"), QStringLiteral("response")},
                               {QStringLiteral("request_id"),
                                object.value(QStringLiteral("request_id"))},
                               {QStringLiteral("command"), object.value(QStringLiteral("command"))},
                               {QStringLiteral("ok"), ok},
                               {QStringLiteral("state"), QJsonObject()},
                               {QStringLiteral("error"),
                                ok ? QString() : QStringLiteral("device refused")}};
    ws->simulateText(QString::fromUtf8(QJsonDocument(response).toJson(QJsonDocument::Compact)));
}

/* 走完「进入」：0x0FEE=1 → 端点 → WS 建链 → configure。返回：全程成功为真。 */
bool enterDevice(FakeBytePort *port, FakeWsTransport *ws, pages::AudioPanel *panel)
{
    panel->findChild<QPushButton *>(QStringLiteral("recordEnterButton"))->click();
    if (!QTest::qWaitFor([port]() { return framesFor(port->written(), 0x0FEE).size() == 1; }, 3000))
    {
        return false;
    }
    /* 8FEE 负载：result=0、enabled=1、192.168.4.1、端口 0x1F90=8080 */
    port->feed(protocol::buildAtFrame(0x8FEE, QByteArray::fromHex("0001C0A804011F90")));
    if (!QTest::qWaitFor([ws]() { return ws->url() == QStringLiteral("ws://192.168.4.1:8080/ws"); },
                         3000))
    {
        return false;
    }
    ws->simulateOpened();
    if (!QTest::qWaitFor([ws]() { return !ws->sent().isEmpty(); }, 3000))
    {
        return false;
    }
    respondToLastCommand(ws, true);
    return QTest::qWaitFor(
        [panel]()
        {
            return panel->findChild<QLabel *>(QStringLiteral("recordStateLabel"))->text()
                   == QStringLiteral("模式配置完成");
        },
        3000);
}

/* 系统临时目录里本控制器生成的 16k 副本集合（joytool_play_*.wav），用来断言什么时候生成/删除。 */
QSet<QString> tempPlaybackFiles()
{
    QSet<QString> files;
    const QDir directory(QDir::tempPath());
    const QStringList names = directory.entryList(QStringList{QStringLiteral("joytool_play_*.wav")},
                                                  QDir::Files);
    for (const QString &name : names)
    {
        files.insert(directory.filePath(name));
    }
    return files;
}

/* 造一份 44.1kHz 单声道 16bit WAV：选它会走「非 16k 要生成临时副本」那条路 (FB-368)。 */
QString writeWideBandWav(const QTemporaryDir &directory)
{
    const QString path = directory.filePath(QStringLiteral("wide.wav"));
    joytool::WavWriter writer;
    QString error;
    if (!writer.open(path, 44100, 1, 2, &error))
    {
        return QString();
    }
    int writtenFrames = 0;
    const QByteArray pcm(4410, '\0');
    if (!writer.writeFrames(pcm, &writtenFrames, &error) || !writer.close(&error))
    {
        writer.close(nullptr);
        return QString();
    }
    return path;
}


/* 0x8FEE 回包负载：result=0、enabled=1、设备 IP、端口 8080。参数：ip 设备 IP。返回：负载字节。 */
QByteArray enableReplyPayload(const QString &ip)
{
    QByteArray payload;
    payload.append(char(0x00));
    payload.append(char(0x01));
    const quint32 raw = QHostAddress(ip).toIPv4Address();
    for (int shift = 24; shift >= 0; shift -= 8)
    {
        payload.append(char((raw >> shift) & 0xFF));
    }
    payload.append(char(0x1F));
    payload.append(char(0x90));
    return payload;
}

/* 数一个控件收到多少次绘制事件：用来断言订阅 Theme::changed 后确实重绘了。 */
class PaintCounter : public QObject
{
public:
    /* 已计到的绘制次数。参数：无。返回：次数。 */
    int count() const
    {
        return m_count;
    }

protected:
    /* 数 Paint 事件。参数：watched 目标控件，event 事件。返回：不拦截。 */
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        Q_UNUSED(watched)
        if (event->type() == QEvent::Paint)
        {
            ++m_count;
        }
        return false;
    }

private:
    int m_count = 0; /* 已收到的 Paint 次数 */
};
}

class TestAudioPanel : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void volumeDefaultsAndSendsOnRelease();
    void gainSlidersSendVoiceParamPayload();
    void curveTypeLabelsAndParamDefaults();
    void curveApplySendsTypeAndParams();
    void curveDbPointsFollowCurveType();
    void sensitivityMarksPendingAndSends();
    void repliesUpdateReadonlyValues();
    void recordCardShowsAllActions();
    void controlAreaWheelScrollsInsteadOfChangingSlider();
    void playWithoutFileShowsError();
    void enterOpensDeviceSocket();
    void statsEventUpdatesMetricsAndCompleteness();
    void themeChangeRefreshesInlineColorsAndCanvas();
    void recordingWritesWavFromWirePcm();
    void recordingRunningFollowsController();
    void disconnectDeletesConvertedWavAndStopsHttp();
    void recordingBusyCoversTransitionWindow();
};

void TestAudioPanel::initTestCase()
{
    qRegisterMetaType<protocol::AtFrame>("protocol::AtFrame");
    qRegisterMetaType<transport::SerialState>("transport::SerialState");
}

/*
 * 音量滑条：初值 50，拖动只改数值，松手才发 0x0402 且负载等于滑条值 (FB-291)。
 * 参数：无。返回：无。
 */
void TestAudioPanel::volumeDefaultsAndSendsOnRelease()
{
    FakeBytePort port;
    pages::SerialBus bus;
    QVERIFY(startBus(&port, &bus));
    pages::AudioPanel panel(&bus);

    QSlider *slider = panel.findChild<QSlider *>(QStringLiteral("volumeSlider"));
    QLabel *value = panel.findChild<QLabel *>(QStringLiteral("volumeValueLabel"));
    QVERIFY(slider != nullptr);
    QVERIFY(value != nullptr);
    QCOMPARE(slider->value(), 50);
    QCOMPARE(value->text(), QStringLiteral("50"));
    QVERIFY(framesFor(port.written(), 0x0402).isEmpty());

    slider->setValue(37);
    QCOMPARE(value->text(), QStringLiteral("37"));
    QVERIFY2(framesFor(port.written(), 0x0402).isEmpty(), "拖动过程中不许下发");

    QVERIFY(QMetaObject::invokeMethod(slider, "sliderReleased"));
    QVERIFY(QTest::qWaitFor([&port]() { return framesFor(port.written(), 0x0402).size() == 1; }, 3000));
    QCOMPARE(framesFor(port.written(), 0x0402).first(), QByteArray(1, char(37)));
}

/*
 * 增益：两路初值 4；松手发 0x0204，负载是两浮点 + RMS 默认 + 曲线类型 (FB-292/293)。
 * 参数：无。返回：无。
 */
void TestAudioPanel::gainSlidersSendVoiceParamPayload()
{
    FakeBytePort port;
    pages::SerialBus bus;
    QVERIFY(startBus(&port, &bus));
    pages::AudioPanel panel(&bus);

    QSlider *micSlider = panel.findChild<QSlider *>(QStringLiteral("micGainSlider"));
    QSlider *aecSlider = panel.findChild<QSlider *>(QStringLiteral("aecGainSlider"));
    QVERIFY(micSlider != nullptr);
    QVERIFY(aecSlider != nullptr);
    QCOMPARE(micSlider->value(), 4);
    QCOMPARE(aecSlider->value(), 4);
    QCOMPARE(panel.findChild<QLabel *>(QStringLiteral("gainCaptionLabel"))->text(),
             QStringLiteral("0~19, 4 = 0dB"));

    micSlider->setValue(19);
    micSlider->setValue(7);
    aecSlider->setValue(4);
    QVERIFY(QMetaObject::invokeMethod(micSlider, "sliderReleased"));
    QVERIFY(QTest::qWaitFor([&port]() { return framesFor(port.written(), 0x0204).size() == 1; }, 3000));
    QCOMPARE(framesFor(port.written(), 0x0204).first(),
             expectedVoiceParam(7.0F, 4.0F, 0, QList<int>()));
}

/*
 * 曲线卡：下拉恰三项且只读，默认「默认曲线」；切到对数/自定义显示对应参数与初值 (FB-314..317)。
 * 参数：无。返回：无。
 */
void TestAudioPanel::curveTypeLabelsAndParamDefaults()
{
    FakeBytePort port;
    pages::SerialBus bus;
    QVERIFY(startBus(&port, &bus));
    pages::AudioPanel panel(&bus);

    QComboBox *combo = panel.findChild<QComboBox *>(QStringLiteral("curveTypeCombo"));
    QVERIFY(combo != nullptr);
    QCOMPARE(combo->count(), 3);
    QCOMPARE(combo->itemText(0), QStringLiteral("默认曲线"));
    QCOMPARE(combo->itemText(1), QStringLiteral("对数曲线"));
    QCOMPARE(combo->itemText(2), QStringLiteral("自定义曲线"));
    QCOMPARE(combo->currentIndex(), 0);
    QVERIFY(panel.findChild<QWidget *>(QStringLiteral("curveDefaultBox"))->isVisibleTo(&panel));

    combo->setCurrentIndex(1);
    QVERIFY(panel.findChild<QWidget *>(QStringLiteral("curveLogBox"))->isVisibleTo(&panel));
    QVERIFY(!panel.findChild<QWidget *>(QStringLiteral("curveCustomBox"))->isVisibleTo(&panel));
    QCOMPARE(panel.findChild<QLineEdit *>(QStringLiteral("curveLogMaxEdit"))->text(),
             QStringLiteral("-1.00"));
    QCOMPARE(panel.findChild<QLineEdit *>(QStringLiteral("curveLogMinEdit"))->text(),
             QStringLiteral("-30.00"));
    QCOMPARE(panel.findChild<QLineEdit *>(QStringLiteral("curveLogKEdit"))->text(),
             QStringLiteral("3.00"));

    combo->setCurrentIndex(2);
    QVERIFY(panel.findChild<QWidget *>(QStringLiteral("curveCustomBox"))->isVisibleTo(&panel));
    QCOMPARE(panel.findChild<QLineEdit *>(QStringLiteral("curveCustomEdit0"))->text(),
             QStringLiteral("-30.00"));
    QCOMPARE(panel.findChild<QLineEdit *>(QStringLiteral("curveCustomEdit10"))->text(),
             QStringLiteral("-3.88"));
    QCOMPARE(panel.findChildren<QLineEdit *>(QStringLiteral("curveCustomEdit0")).size(), 1);
    for (int index = 0; index < 11; ++index)
    {
        QVERIFY2(panel.findChild<QLineEdit *>(QStringLiteral("curveCustomEdit%1").arg(index))
                     != nullptr,
                 "自定义曲线必须恰好 11 个采样点输入框");
    }
    QCOMPARE(panel.findChild<QLabel *>(QStringLiteral("curveStateLabel"))->text(),
             QStringLiteral("待下发"));
}

/*
 * 「下发曲线」：对数默认参数与增益合并成一帧 0x0204 (FB-323)。
 * 参数：无。返回：无。
 */
void TestAudioPanel::curveApplySendsTypeAndParams()
{
    FakeBytePort port;
    pages::SerialBus bus;
    QVERIFY(startBus(&port, &bus));
    pages::AudioPanel panel(&bus);

    panel.findChild<QComboBox *>(QStringLiteral("curveTypeCombo"))->setCurrentIndex(1);
    panel.findChild<QPushButton *>(QStringLiteral("curveApplyButton"))->click();
    QVERIFY(QTest::qWaitFor([&port]() { return framesFor(port.written(), 0x0204).size() == 1; }, 3000));
    QCOMPARE(framesFor(port.written(), 0x0204).first(),
             expectedVoiceParam(4.0F, 4.0F, 1, QList<int>{-100, -3000, 300}));
}

/*
 * 曲线点位换算：默认曲线没有折线；对数默认首项 -70、第二档 -30、末档 -1 (FB-320)。
 * 参数：无。返回：无。
 */
void TestAudioPanel::curveDbPointsFollowCurveType()
{
    FakeBytePort port;
    pages::SerialBus bus;
    QVERIFY(startBus(&port, &bus));
    pages::AudioPanel panel(&bus);

    QVERIFY(panel.curveDbPoints().isEmpty());

    panel.findChild<QComboBox *>(QStringLiteral("curveTypeCombo"))->setCurrentIndex(1);
    const QList<double> logPoints = panel.curveDbPoints();
    QCOMPARE(logPoints.size(), 101);
    QCOMPARE(logPoints.at(0), -70.0);
    QCOMPARE(logPoints.at(1), -30.0);
    QCOMPARE(logPoints.at(100), -1.0);

    panel.findChild<QComboBox *>(QStringLiteral("curveTypeCombo"))->setCurrentIndex(2);
    const QList<double> customPoints = panel.curveDbPoints();
    QCOMPARE(customPoints.size(), 101);
    QCOMPARE(customPoints.at(1), -30.0);
    QCOMPARE(customPoints.at(100), -3.88);
}

/*
 * 灵敏度：拖动只改数值并置待下发、刷新实际阈值；点下发才发 0x041E 两字节 (FB-295..298)。
 * 参数：无。返回：无。
 */
void TestAudioPanel::sensitivityMarksPendingAndSends()
{
    FakeBytePort port;
    pages::SerialBus bus;
    QVERIFY(startBus(&port, &bus));
    pages::AudioPanel panel(&bus);

    QSlider *wakeup = panel.findChild<QSlider *>(QStringLiteral("sensWakeupSlider"));
    QSlider *cmd = panel.findChild<QSlider *>(QStringLiteral("sensCmdSlider"));
    QLabel *state = panel.findChild<QLabel *>(QStringLiteral("sensStateLabel"));
    QLabel *actual = panel.findChild<QLabel *>(QStringLiteral("sensActualLabel"));
    QVERIFY(wakeup != nullptr);
    QVERIFY(cmd != nullptr);
    QCOMPARE(panel.findChild<QLabel *>(QStringLiteral("sensWakeupValueLabel"))->text(),
             QStringLiteral("0.0"));
    QCOMPARE(state->text(), QStringLiteral("待下发"));
    QVERIFY2(actual->text().contains(QStringLiteral("实际阈值: 唤醒词 -4.0 / 命令词 -4.0")),
             qPrintable(actual->text()));

    /* 先把状态改成已下发，模拟上一次下发成功后拖动必须回到待下发 */
    state->setText(QStringLiteral("已下发"));
    wakeup->setValue(25);
    QCOMPARE(state->text(), QStringLiteral("待下发"));
    QCOMPARE(panel.findChild<QLabel *>(QStringLiteral("sensWakeupValueLabel"))->text(),
             QStringLiteral("2.5"));
    QVERIFY2(actual->text().contains(QStringLiteral("实际阈值: 唤醒词 -1.5 / 命令词 -4.0")),
             qPrintable(actual->text()));
    QVERIFY(framesFor(port.written(), 0x041E).isEmpty());

    cmd->setValue(-10);
    QCOMPARE(panel.findChild<QLabel *>(QStringLiteral("sensCmdValueLabel"))->text(),
             QStringLiteral("-1.0"));

    panel.findChild<QPushButton *>(QStringLiteral("sensApplyButton"))->click();
    QVERIFY(QTest::qWaitFor([&port]() { return framesFor(port.written(), 0x041E).size() == 1; }, 3000));
    QCOMPARE(framesFor(port.written(), 0x041E).first(), QByteArray::fromHex("19F6"));
}

/*
 * 回包映射：0x8401 音量、0x8204 增益与曲线状态、0x841E 灵敏度状态 (FB-329..331)。
 * 参数：无。返回：无。
 */
void TestAudioPanel::repliesUpdateReadonlyValues()
{
    FakeBytePort port;
    pages::SerialBus bus;
    QVERIFY(startBus(&port, &bus));
    pages::AudioPanel panel(&bus);

    QLabel *volume = panel.findChild<QLabel *>(QStringLiteral("stVolumeLabel"));
    QLabel *mic = panel.findChild<QLabel *>(QStringLiteral("stMicLabel"));
    QLabel *aec = panel.findChild<QLabel *>(QStringLiteral("stAecLabel"));
    QLabel *curveState = panel.findChild<QLabel *>(QStringLiteral("curveStateLabel"));
    QLabel *sensState = panel.findChild<QLabel *>(QStringLiteral("sensStateLabel"));
    QCOMPARE(volume->text(), QStringLiteral("--"));
    QCOMPARE(mic->text(), QStringLiteral("--"));

    panel.handleAtFrame(protocol::parseAtFrame(protocol::buildAtFrame(0x8401, QByteArray(1, 37))));
    QCOMPARE(volume->text(), QStringLiteral("37"));
    /* 空负载不改任何显示 */
    panel.handleAtFrame(protocol::parseAtFrame(protocol::buildAtFrame(0x8401)));
    QCOMPARE(volume->text(), QStringLiteral("37"));

    panel.handleAtFrame(protocol::parseAtFrame(protocol::buildAtFrame(0x8204, QByteArray(1, 0))));
    QCOMPARE(mic->text(), QStringLiteral("4"));
    QCOMPARE(aec->text(), QStringLiteral("4"));
    QCOMPARE(curveState->text(), QStringLiteral("已下发"));

    panel.handleAtFrame(protocol::parseAtFrame(protocol::buildAtFrame(0x8204, QByteArray(1, 1))));
    QCOMPARE(mic->text(), QStringLiteral("失败"));
    QCOMPARE(aec->text(), QStringLiteral("失败"));
    QCOMPARE(curveState->text(), QStringLiteral("下发失败"));

    panel.handleAtFrame(protocol::parseAtFrame(protocol::buildAtFrame(0x841E, QByteArray(1, 0))));
    QCOMPARE(sensState->text(), QStringLiteral("已下发"));
    panel.handleAtFrame(protocol::parseAtFrame(protocol::buildAtFrame(0x841E, QByteArray(1, 1))));
    QCOMPARE(sensState->text(), QStringLiteral("下发失败"));
}

/*
 * 录音卡与回包卡的控件必须真的落在可见区域里：右侧的动作与状态最容易被挤没 (FB-308..313、FB-327)。
 * 参数：无。返回：无。
 */
void TestAudioPanel::recordCardShowsAllActions()
{
    FakeBytePort port;
    pages::SerialBus bus;
    QVERIFY(startBus(&port, &bus));
    pages::AudioPanel panel(&bus);
    panel.resize(1400, 900);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    const QStringList required = {
        QStringLiteral("recordWifiLabel"),  QStringLiteral("recordIpLabel"),
        QStringLiteral("recordMode1Button"), QStringLiteral("recordMode2Button"),
        QStringLiteral("recordEnterButton"), QStringLiteral("recordStartButton"),
        QStringLiteral("recordStopButton"),  QStringLiteral("recordExitButton"),
        QStringLiteral("recordChooseWavButton"), QStringLiteral("playFileLabel"),
        QStringLiteral("playLoopChip"),      QStringLiteral("recordPlayButton"),
        QStringLiteral("recordStopPlayButton"), QStringLiteral("audioRefreshButton"),
        QStringLiteral("stVolumeLabel"),     QStringLiteral("recordMetricsText"),
        QStringLiteral("curveCanvas"),       QStringLiteral("volumeSlider"),
        QStringLiteral("sensApplyButton"),   QStringLiteral("curveApplyButton")};
    for (const QString &name : required)
    {
        QWidget *widget = panel.findChild<QWidget *>(name);
        QVERIFY2(widget != nullptr, qPrintable(name + QStringLiteral(" 不存在")));
        QVERIFY2(widget->isVisible(), qPrintable(name + QStringLiteral(" 不可见")));
        QVERIFY2(widget->width() > 0 && widget->height() > 0,
                 qPrintable(name + QStringLiteral(" 尺寸为 0")));
    }
}

/*
 * 控制区滚轮：指针停在滑条上滚一格，控制区滚 3 个单位×20 像素且滑条值不变 (FB-290)。
 * 参数：无。返回：无。
 */
void TestAudioPanel::controlAreaWheelScrollsInsteadOfChangingSlider()
{
    FakeBytePort port;
    pages::SerialBus bus;
    QVERIFY(startBus(&port, &bus));
    pages::AudioPanel panel(&bus);
    panel.resize(900, 360);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    QScrollArea *scroll = panel.findChild<QScrollArea *>(QStringLiteral("audioScroll"));
    QSlider *slider = panel.findChild<QSlider *>(QStringLiteral("micGainSlider"));
    QVERIFY(scroll != nullptr);
    QVERIFY(slider != nullptr);
    QScrollBar *bar = scroll->verticalScrollBar();
    QVERIFY2(bar->maximum() > bar->minimum(), "控制区内容必须比可视区高才能测滚动");
    const int scrollBefore = bar->value();
    const int sliderBefore = slider->value();

    QWheelEvent wheel(QPointF(10, 10), slider->mapToGlobal(QPointF(10, 10)), QPoint(0, 0),
                      QPoint(0, 120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(slider, &wheel);
    QCOMPARE(bar->value(), qMax(bar->minimum(), scrollBefore - 3 * 20));
    QCOMPARE(slider->value(), sliderBefore);
}

/*
 * 播放前置检查：没选 WAV 就点播放，只在「设备」行写错误文字，界面不崩 (FB-339/370)。
 * 参数：无。返回：无。
 */
void TestAudioPanel::playWithoutFileShowsError()
{
    FakeBytePort port;
    pages::SerialBus bus;
    QVERIFY(startBus(&port, &bus));
    pages::AudioPanel panel(&bus);

    panel.findChild<QPushButton *>(QStringLiteral("recordPlayButton"))->click();
    QVERIFY(QTest::qWaitFor(
        [&panel]()
        {
            return panel.findChild<QPlainTextEdit *>(QStringLiteral("deviceStateText"))
                       ->toPlainText()
                   == QStringLiteral("错误：请先选择 WAV");
        },
        3000));
}

/*
 * 进入录音：0x0FEE=1 → 解析端点 → WS 建链 → configure(六键参数) (FB-303/345)。
 * 参数：无。返回：无。
 */
void TestAudioPanel::enterOpensDeviceSocket()
{
    FakeBytePort port;
    pages::SerialBus bus;
    QVERIFY(startBus(&port, &bus));
    FakeWsTransport ws;
    pages::AudioPanel panel(&bus);
    panel.setWsTransport(&ws);

    QVERIFY(enterDevice(&port, &ws, &panel));
    QCOMPARE(panel.findChild<QLabel *>(QStringLiteral("recordWifiLabel"))->text(),
             QStringLiteral("test1 已连接 192.168.4.1"));
    QCOMPARE(panel.findChild<QLabel *>(QStringLiteral("recordIpLabel"))->text(),
             QStringLiteral("192.168.4.1"));

    const QJsonObject request = QJsonDocument::fromJson(ws.sent().first().toUtf8()).object();
    QCOMPARE(request.value(QStringLiteral("command")).toString(), QStringLiteral("configure"));
    const QJsonObject params = request.value(QStringLiteral("params")).toObject();
    QCOMPARE(params.value(QStringLiteral("sample_rate")).toInt(), 16000);
    QCOMPARE(params.value(QStringLiteral("bits_per_sample")).toInt(), 16);
    QCOMPARE(params.value(QStringLiteral("channels")).toInt(), 4);
    QCOMPARE(params.value(QStringLiteral("mic_gain")).toInt(), 34);
    QCOMPARE(params.value(QStringLiteral("channel_type")).toString(), QStringLiteral("MRNN"));
    QCOMPARE(params.value(QStringLiteral("joytool_mode")).toInt(), 1);
}

/*
 * 设备统计事件：序号取 upFrames-1、丢帧取 sequenceGaps，并据此把本轮判为不完整 (FB-363/361)。
 * 参数：无。返回：无。
 */
void TestAudioPanel::statsEventUpdatesMetricsAndCompleteness()
{
    FakeBytePort port;
    pages::SerialBus bus;
    QVERIFY(startBus(&port, &bus));
    FakeWsTransport ws;
    QTemporaryDir directory;
    pages::AudioPanel panel(&bus);
    panel.setWsTransport(&ws);
    panel.setAppDir(directory.path());
    QVERIFY(enterDevice(&port, &ws, &panel));

    panel.findChild<QPushButton *>(QStringLiteral("recordStartButton"))->click();
    QVERIFY(QTest::qWaitFor([&ws]() { return ws.sent().size() == 2; }, 3000));
    respondToLastCommand(&ws, true);
    QVERIFY(QTest::qWaitFor([&ws]() { return ws.sent().size() == 3; }, 3000));
    respondToLastCommand(&ws, true);
    ws.simulateBinary(QByteArray::fromHex("E803" "18FC" "0000" "0000"));

    ws.simulateText(QStringLiteral("{\"type\":\"event\",\"event\":\"stats\",\"upFrames\":100,"
                                   "\"sequenceGaps\":3,\"queueDrops\":2,\"wsErrors\":1}"));
    /* 指标按 250ms 节流：等过节流窗口再喂一帧，新统计才会随指标一起刷出来 (FB-359/363) */
    QTest::qWait(300);
    ws.simulateBinary(QByteArray::fromHex("E803" "18FC" "0000" "0000"));
    QVERIFY(QTest::qWaitFor(
        [&panel]()
        {
            const QString text = panel.findChild<QPlainTextEdit *>(QStringLiteral("recordMetricsText"))
                                     ->toPlainText();
            return text.contains(QStringLiteral("序号 99")) && text.contains(QStringLiteral("缺失 3"))
                   && text.contains(QStringLiteral("设备队列丢帧 2 · WS错误 1"));
        },
        3000));

    panel.findChild<QPushButton *>(QStringLiteral("recordStopButton"))->click();
    QVERIFY(QTest::qWaitFor([&ws]() { return ws.sent().size() == 4; }, 3000));
    respondToLastCommand(&ws, true);
    QVERIFY(QTest::qWaitFor(
        [&panel]()
        {
            return panel.findChild<QLabel *>(QStringLiteral("recordStateLabel"))->text()
                   == QStringLiteral("已停止（存在缺失）");
        },
        3000));
}

/*
 * 换配色：本页构造期内联样式与曲线画布都要跟着 Theme::changed 重刷 (t29 / theme-audit 锚点 1-23)。
 * 参数：无。返回：无。
 */
void TestAudioPanel::themeChangeRefreshesInlineColorsAndCanvas()
{
    FakeBytePort port;
    pages::SerialBus bus;
    QVERIFY(startBus(&port, &bus));
    pages::AudioPanel panel(&bus);
    panel.resize(1200, 900);
    panel.show();
    QVERIFY(QTest::qWaitForWindowExposed(&panel));

    widgets::theme::Theme *theme = widgets::theme::Theme::instance();
    theme->setPalette(QStringLiteral("graphite"));
    QCoreApplication::processEvents();

    QLabel *volume = panel.findChild<QLabel *>(QStringLiteral("volumeValueLabel"));
    QLabel *caption = panel.findChild<QLabel *>(QStringLiteral("gainCaptionLabel"));
    QPlainTextEdit *metrics = panel.findChild<QPlainTextEdit *>(QStringLiteral("recordMetricsText"));
    QWidget *canvas = panel.findChild<QWidget *>(QStringLiteral("curveCanvas"));
    QVERIFY(volume != nullptr && caption != nullptr && metrics != nullptr && canvas != nullptr);
    const QString graphiteVolumeStyle = volume->styleSheet();
    QVERIFY2(graphiteVolumeStyle.contains(widgets::theme::getColor(QStringLiteral("accent"))),
             qPrintable(graphiteVolumeStyle));
    QVERIFY2(caption->styleSheet().contains(widgets::theme::getColor(QStringLiteral("muted"))),
             qPrintable(caption->styleSheet()));
    QVERIFY2(metrics->styleSheet().contains(widgets::theme::getColor(QStringLiteral("card"))),
             qPrintable(metrics->styleSheet()));

    PaintCounter counter;
    canvas->installEventFilter(&counter);
    QVERIFY(theme->setPalette(QStringLiteral("ivory")));
    QTest::qWait(150);

    QVERIFY2(counter.count() > 0, "曲线画布必须订阅 Theme::changed 重绘");
    QVERIFY2(volume->styleSheet() != graphiteVolumeStyle, "换配色后音量数值颜色必须重设");
    QVERIFY2(volume->styleSheet().contains(widgets::theme::getColor(QStringLiteral("accent"))),
             qPrintable(volume->styleSheet()));
    QVERIFY2(caption->styleSheet().contains(widgets::theme::getColor(QStringLiteral("muted"))),
             qPrintable(caption->styleSheet()));
    QVERIFY2(metrics->styleSheet().contains(widgets::theme::getColor(QStringLiteral("card"))),
             qPrintable(metrics->styleSheet()));
    /* 画布按新 token 重画：左上角应是当前 terminal_bg，不能残留上一套配色的深色底 */
    QCOMPARE(canvas->grab().toImage().pixelColor(2, 2),
             QColor(widgets::theme::getColor(QStringLiteral("terminal_bg"))));

    theme->setPalette(QStringLiteral("graphite"));
}

/*
 * 录音全链路：开始→PCM 落盘→停止；WAV 是双声道 16bit 16kHz (FB-347..351)。
 * 参数：无。返回：无。
 */
void TestAudioPanel::recordingWritesWavFromWirePcm()
{
    FakeBytePort port;
    pages::SerialBus bus;
    QVERIFY(startBus(&port, &bus));
    FakeWsTransport ws;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    pages::AudioPanel panel(&bus);
    panel.setWsTransport(&ws);
    panel.setAppDir(directory.path());
    QVERIFY(enterDevice(&port, &ws, &panel));

    /* 开始：configure → 建 WAV → start_recording，两条 RPC 依次回包 */
    panel.findChild<QPushButton *>(QStringLiteral("recordStartButton"))->click();
    QVERIFY(QTest::qWaitFor([&ws]() { return ws.sent().size() == 2; }, 3000));
    QCOMPARE(QJsonDocument::fromJson(ws.sent().at(1).toUtf8())
                 .object()
                 .value(QStringLiteral("command"))
                 .toString(),
             QStringLiteral("configure"));
    respondToLastCommand(&ws, true);
    QVERIFY(QTest::qWaitFor([&ws]() { return ws.sent().size() == 3; }, 3000));
    QCOMPARE(QJsonDocument::fromJson(ws.sent().at(2).toUtf8())
                 .object()
                 .value(QStringLiteral("command"))
                 .toString(),
             QStringLiteral("start_recording"));
    respondToLastCommand(&ws, true);
    QVERIFY(QTest::qWaitFor(
        [&panel]()
        {
            return panel.findChild<QLabel *>(QStringLiteral("recordStateLabel"))->text()
                   == QStringLiteral("正在录音");
        },
        3000));
    QVERIFY(!panel.findChild<QRadioButton *>(QStringLiteral("recordMode1Button"))->isEnabled());
    const QString fileName = panel.findChild<QPlainTextEdit *>(QStringLiteral("recordFileText"))
                                 ->toPlainText();
    QVERIFY2(fileName.endsWith(QStringLiteral("_mic_raw_aec_ref.wav")), qPrintable(fileName));

    /* 一帧四声道 PCM：CH0=1000、CH1=-1000、补零两路；只前两路落盘 */
    const QByteArray wire = QByteArray::fromHex("E803" "18FC" "0000" "0000");
    ws.simulateBinary(wire);
    QVERIFY(QTest::qWaitFor(
        [&panel]()
        {
            return panel.findChild<QPlainTextEdit *>(QStringLiteral("recordMetricsText"))
                ->toPlainText()
                .contains(QStringLiteral("帧 1"));
        },
        3000));
    const QString metrics = panel.findChild<QPlainTextEdit *>(QStringLiteral("recordMetricsText"))
                                ->toPlainText();
    QVERIFY2(metrics.contains(QStringLiteral("CH1 peak/rms 1000/1000.0 clip 0")),
             qPrintable(metrics));

    /* 停止：出最终指标、关文件并回报完整性 */
    panel.findChild<QPushButton *>(QStringLiteral("recordStopButton"))->click();
    QVERIFY(QTest::qWaitFor([&ws]() { return ws.sent().size() == 4; }, 3000));
    respondToLastCommand(&ws, true);
    QVERIFY(QTest::qWaitFor(
        [&panel]()
        {
            return panel.findChild<QLabel *>(QStringLiteral("recordStateLabel"))->text()
                   == QStringLiteral("已停止（完整）");
        },
        3000));
    const QString closedText = panel.findChild<QPlainTextEdit *>(QStringLiteral("recordFileText"))
                                   ->toPlainText();
    QVERIFY2(closedText.endsWith(QStringLiteral("· 完整")), qPrintable(closedText));

    /* 打开落盘文件核对格式与声道抽取 */
    const QString path = directory.filePath(QStringLiteral("wav/") + fileName);
    joytool::WavReader reader;
    QString error;
    QVERIFY2(reader.open(path, &error), qPrintable(error));
    QCOMPARE(reader.info().channels, 2);
    QCOMPARE(reader.info().sampleWidth, 2);
    QCOMPARE(reader.info().sampleRate, 16000);
    QCOMPARE(reader.info().dataBytes, qint64(4));
    QCOMPARE(reader.readPcmData(&error), QByteArray::fromHex("E80318FC"));
}

/*
 * FB-040（经裁决修复的偏离）：串口掉线时除停 WS/HTTP，还要删掉本轮临时 16k 副本。
 * 断言：掉线前副本存在且 HTTP 在监听；掉线后副本消失、同一端口连不上。
 * 参数：无。返回：无。
 */
void TestAudioPanel::disconnectDeletesConvertedWavAndStopsHttp()
{
    /* 用可路由的外部地址当设备 IP：绑到自己地址时 QUdpSocket 会落到回环，lanIpFor 会拒绝。 */
    const QString lanIp = QStringLiteral("192.0.2.1");

    FakeBytePort port;
    pages::SerialBus bus;
    QVERIFY(startBus(&port, &bus));
    FakeWsTransport ws;
    pages::AudioRecordController controller(&bus);
    controller.setWsTransport(&ws);
    QString httpAddress;
    QStringList errors;
    pages::AudioRecordController::Callbacks callbacks;
    callbacks.http = [&httpAddress](const QString &text) { httpAddress = text; };
    callbacks.error = [&errors](const QString &text) { errors.append(text); };
    controller.setCallbacks(callbacks);

    /* 进入：0x0FEE=1 → 端点回包 → WS 建链 → configure 回包，拿到设备端点 */
    controller.enter();
    QVERIFY(QTest::qWaitFor([&port]()
    {
        return framesFor(port.written(), 0x0FEE).size() == 1;
    }, 3000));
    port.feed(protocol::buildAtFrame(0x8FEE, enableReplyPayload(lanIp)));
    QVERIFY(QTest::qWaitFor([&ws, &lanIp]()
    {
        return ws.url() == QStringLiteral("ws://%1:8080/ws").arg(lanIp);
    }, 3000));
    ws.simulateOpened();
    QVERIFY(QTest::qWaitFor([&ws]() { return !ws.sent().isEmpty(); }, 3000));
    respondToLastCommand(&ws, true);
    QVERIFY2(errors.isEmpty(), qPrintable(errors.join(QStringLiteral(" | "))));

    /* 选 44.1kHz 文件：控制器生成一份临时 16k 副本 */
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QSet<QString> beforeSelect = tempPlaybackFiles();
    const QString wide = writeWideBandWav(directory);
    QVERIFY(!wide.isEmpty());
    controller.selectWav(wide);
    QCOMPARE(tempPlaybackFiles().size(), beforeSelect.size() + 1);

    /* 起播放：HTTP 监听 + 设备命令，回包后断言端口真的在听 */
    const int sentBeforePlay = ws.sent().size();
    controller.play(true);
    QVERIFY2(QTest::qWaitFor([&httpAddress]() { return !httpAddress.isEmpty(); }, 3000),
             qPrintable(errors.join(QStringLiteral(" | "))));
    QVERIFY(QTest::qWaitFor([&ws, sentBeforePlay]()
    {
        return ws.sent().size() > sentBeforePlay;
    }, 3000));
    respondToLastCommand(&ws, true);
    const quint16 httpPort = quint16(httpAddress.section(QLatin1Char(':'), 1).toUShort());
    QVERIFY2(httpPort != 0, qPrintable(httpAddress));
    QTcpSocket probe;
    probe.connectToHost(QHostAddress::LocalHost, httpPort);
    QVERIFY2(probe.waitForConnected(2000), "播放服务没起来，后面的断言不成立");
    probe.disconnectFromHost();

    /* 掉线：临时副本删掉、HTTP 端口释放 */
    controller.handleDeviceDisconnect();
    QCOMPARE(tempPlaybackFiles(), beforeSelect);
    QTcpSocket again;
    again.connectToHost(QHostAddress::LocalHost, httpPort);
    QVERIFY2(!again.waitForConnected(500), "掉线后 HTTP 还在监听");
}

/*
 * 录音占用状态跟着控制器走：进入后报 true，退出（关 WS 与设备服务）后报回 false (FB-131、FB-135)。
 * 参数：无。返回：无。
 */
void TestAudioPanel::recordingRunningFollowsController()
{
    FakeBytePort port;
    pages::SerialBus bus;
    QVERIFY(startBus(&port, &bus));
    FakeWsTransport ws;
    pages::AudioPanel panel(&bus);
    panel.setWsTransport(&ws);
    QSignalSpy spy(&panel, &pages::AudioPanel::recordingRunningChanged);
    QVERIFY(spy.isValid());

    QVERIFY(enterDevice(&port, &ws, &panel));
    QVERIFY2(!spy.isEmpty(), "进入录音后必须报一次占用状态");
    QCOMPARE(spy.last().at(0).toBool(), true);

    /* 退出：先回 exit_recording，再回 0x0FEE=0 的关闭应答，控制器关掉 WS 之后才算退出。 */
    panel.findChild<QPushButton *>(QStringLiteral("recordExitButton"))->click();
    QVERIFY(QTest::qWaitFor([&ws]() { return ws.sent().size() >= 2; }, 3000));
    respondToLastCommand(&ws, true);
    QVERIFY(QTest::qWaitFor([&port]() { return framesFor(port.written(), 0x0FEE).size() == 2; }, 3000));
    port.feed(protocol::buildAtFrame(0x8FEE, QByteArray::fromHex("0000000000000000")));
    QVERIFY(QTest::qWaitFor(
        [&spy]()
        {
            return !spy.isEmpty() && spy.last().at(0).toBool() == false;
        },
        3000));
}

/*
 * 过渡期挡发送（FB-131 / t35）：源码守卫是 connected or _record_busy，点「进入」到建链完成
 * 这段也必须占着；退出并把最后一个回包收完、彻底空闲后才恢复。
 * 参数：无。返回：无。
 */
void TestAudioPanel::recordingBusyCoversTransitionWindow()
{
    FakeBytePort port;
    pages::SerialBus bus;
    QVERIFY(startBus(&port, &bus));
    FakeWsTransport ws;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    pages::AudioPanel panel(&bus);
    panel.setWsTransport(&ws);
    panel.setAppDir(directory.path());
    QSignalSpy spy(&panel, &pages::AudioPanel::recordingRunningChanged);
    const auto lastValue = [&spy]()
    {
        return !spy.isEmpty() && spy.last().at(0).toBool();
    };

    /* ① 刚点「进入」：WS 还没建链，也必须报「占着」 */
    panel.findChild<QPushButton *>(QStringLiteral("recordEnterButton"))->click();
    QCOMPARE(spy.count(), 1);
    QCOMPARE(lastValue(), true);
    QVERIFY2(ws.url().isEmpty(), "还没发 0x8FEE 回包就建链了，时序假设不成立");

    /* ② 走完建链与 configure：仍然占着 */
    QVERIFY(QTest::qWaitFor([&port]()
    {
        return framesFor(port.written(), 0x0FEE).size() == 1;
    }, 3000));
    port.feed(protocol::buildAtFrame(0x8FEE, QByteArray::fromHex("0001C0A804011F90")));
    QVERIFY(QTest::qWaitFor([&ws]() { return !ws.url().isEmpty(); }, 3000));
    ws.simulateOpened();
    QVERIFY(QTest::qWaitFor([&ws]() { return !ws.sent().isEmpty(); }, 3000));
    respondToLastCommand(&ws, true);
    QCOMPARE(lastValue(), true);

    /* ③ 退出：退出过程仍占着，0x0FEE=0 回包收尾后才恢复 */
    const int sentBeforeExit = ws.sent().size();
    panel.findChild<QPushButton *>(QStringLiteral("recordExitButton"))->click();
    QCOMPARE(lastValue(), true);
    QVERIFY(QTest::qWaitFor([&ws, sentBeforeExit]()
    {
        return ws.sent().size() > sentBeforeExit;
    }, 3000));
    respondToLastCommand(&ws, true);
    QVERIFY(QTest::qWaitFor([&port]()
    {
        return framesFor(port.written(), 0x0FEE).size() == 2;
    }, 3000));
    port.feed(protocol::buildAtFrame(0x8FEE, QByteArray::fromHex("0000C0A804011F90")));
    QVERIFY2(QTest::qWaitFor([&spy]()
    {
        return !spy.isEmpty() && !spy.last().at(0).toBool();
    }, 3000), "退出后没有恢复成空闲");
}

QTEST_MAIN(TestAudioPanel)
#include "test_audio_panel.moc"
