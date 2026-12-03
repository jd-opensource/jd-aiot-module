#include "model/pcm.h"

#include <QtTest/QtTest>

#include <initializer_list>

namespace
{
/* 按给定样本值拼小端 16bit PCM，用来造输入与期望输出 */
QByteArray pcm16(std::initializer_list<int> values)
{
    QByteArray pcm;
    for (int value : values)
    {
        const quint16 raw = quint16(qint16(value));
        pcm.append(char(raw & 0xFF));
        pcm.append(char((raw >> 8) & 0xFF));
    }
    return pcm;
}

/* 生成从 0 开始的递增样本序列，长度 count，用于重采样长度与端点检查 */
QByteArray rampSamples(int count)
{
    QByteArray pcm;
    for (int value = 0; value < count; ++value)
    {
        pcm.append(pcm16({value}));
    }
    return pcm;
}
} // namespace

/* PCM 用例：四声道抽两路、双→单混音、整数线性插值重采样、音量曲线 dB、录音质量统计 */
class TestPcmConvert : public QObject
{
    Q_OBJECT

private slots:
    void extractsFirstTwoChannels();
    void rejectsBadWireLength();
    void mixesStereoToMono();
    void resampleUpsamplesLengthAndEndpoints();
    void resampleDownsamplesRoundedCount();
    void resampleKeepsSameRate();
    void resampleRejectsBadRate();
    void volumeCurveLogShape();
    void volumeCurveCustomShape();
    void volumeCurveDefaultTypeReturnsEmpty();
    void statsCountsPeakClipAndRms();
    void statsCompletenessFlags();
    void statsSecondsFromBytes();
    void statsRejectsBadFrameLength();
};

void TestPcmConvert::extractsFirstTwoChannels()
{
    const QByteArray wire = pcm16({258, 772, 1286, 1800});
    QByteArray stereo;
    QVERIFY(joytool::extractStereoFromWire(wire, &stereo));
    QCOMPARE(stereo.size(), 4);
    QCOMPARE(stereo, pcm16({258, 772}));
}

void TestPcmConvert::rejectsBadWireLength()
{
    QByteArray stereo = pcm16({1, 2});
    QVERIFY(!joytool::extractStereoFromWire(QByteArray(7, '\0'), &stereo));
    QVERIFY(stereo.isEmpty());
    QVERIFY(!joytool::extractStereoFromWire(QByteArray(), &stereo));
}

void TestPcmConvert::mixesStereoToMono()
{
    const QByteArray stereo = pcm16({100, 200, -100, -200});
    QCOMPARE(joytool::mixStereoToMono(stereo), pcm16({150, -150}));

    const QByteArray oddTail = pcm16({100, 200}) + QByteArray(1, '\x7f');
    QCOMPARE(joytool::mixStereoToMono(oddTail), pcm16({150}));
}

void TestPcmConvert::resampleUpsamplesLengthAndEndpoints()
{
    const QByteArray source = rampSamples(100);
    const QByteArray output = joytool::resampleLinear(source, 8000, 16000);
    QCOMPARE(output.size(), 400);
    QCOMPARE(output.left(2), pcm16({0}));
    QCOMPARE(output.right(2), pcm16({99}));
    QCOMPARE(output.mid(4, 2), pcm16({1}));
}

void TestPcmConvert::resampleDownsamplesRoundedCount()
{
    const QByteArray source = rampSamples(441);
    const QByteArray output = joytool::resampleLinear(source, 44100, 16000);
    QCOMPARE(source.size(), 882);
    QCOMPARE(output.size(), 320);
    QCOMPARE(output.left(2), pcm16({0}));
}

void TestPcmConvert::resampleKeepsSameRate()
{
    const QByteArray source = pcm16({5, -5, 7});
    QCOMPARE(joytool::resampleLinear(source, 16000, 16000), source);
}

void TestPcmConvert::resampleRejectsBadRate()
{
    const QByteArray source = rampSamples(4);
    QVERIFY(joytool::resampleLinear(source, 0, 16000).isEmpty());
    QVERIFY(joytool::resampleLinear(QByteArray(), 8000, 16000).isEmpty());
}

void TestPcmConvert::volumeCurveLogShape()
{
    const QList<int> params = {-100, -3000, 300};
    const QList<double> points = joytool::volumeCurveDbPoints(joytool::kVolumeCurveLog, params);
    QCOMPARE(points.size(), joytool::kVolumeSteps);
    QCOMPARE(points.at(0), -70.0);
    QCOMPARE(points.at(1), -30.0);
    QCOMPARE(points.at(100), -1.0);
    for (int index = 1; index < points.size(); ++index)
    {
        QVERIFY(points.at(index) >= points.at(index - 1));
    }
}

void TestPcmConvert::volumeCurveCustomShape()
{
    const QList<int> params = {-3000, -1694, -1301, -1061, -908, -800,
                               -700,  -600,  -500,  -400,  -100};
    const QList<double> points = joytool::volumeCurveDbPoints(joytool::kVolumeCurveCustom, params);
    QCOMPARE(points.size(), joytool::kVolumeSteps);
    QCOMPARE(points.at(0), -70.0);
    QCOMPARE(points.at(1), -30.0);
    QCOMPARE(points.at(100), -1.0);
    const double expected = -30.0 + 13.06 * 4.0 / 9.0;
    QVERIFY(qAbs(points.at(5) - expected) < 1e-9);
}

void TestPcmConvert::volumeCurveDefaultTypeReturnsEmpty()
{
    const QList<int> params = {-100, -3000, 300};
    QVERIFY(joytool::volumeCurveDbPoints(0, params).isEmpty());
    QVERIFY(joytool::volumeCurveDbPoints(9, params).isEmpty());
}

void TestPcmConvert::statsCountsPeakClipAndRms()
{
    joytool::PcmStats stats;
    stats.addFrame(pcm16({32767, -32768}));
    QCOMPARE(stats.frames, 1);
    QCOMPARE(stats.pcmBytes, qint64(4));
    QCOMPARE(stats.peaks[0], 32767);
    QCOMPARE(stats.peaks[1], 32768);
    QCOMPARE(stats.clipCounts[0], 1);
    QCOMPARE(stats.clipCounts[1], 1);
    QCOMPARE(stats.channelSamples, 1);
    QVERIFY(qAbs(stats.rms(0) - 32767.0) < 1e-6);
}

void TestPcmConvert::statsCompletenessFlags()
{
    joytool::PcmStats stats;
    QVERIFY(!stats.isComplete());
    stats.addFrame(pcm16({100, 100}));
    QVERIFY(stats.isComplete());

    stats.countIncomplete();
    QVERIFY(!stats.isComplete());
    stats.reset();
    QVERIFY(!stats.isComplete());

    stats.addFrame(pcm16({100, 100}));
    stats.sequenceGaps = 1;
    QVERIFY(!stats.isComplete());
    stats.sequenceGaps = 0;

    stats.deviceQueueDrops = 2;
    QVERIFY(!stats.isComplete());
    stats.deviceQueueDrops = 0;

    stats.deviceWsErrors = 1;
    QVERIFY(!stats.isComplete());
    stats.deviceWsErrors = 0;
    QVERIFY(stats.isComplete());

    stats.aborted = true;
    QVERIFY(!stats.isComplete());
}

void TestPcmConvert::statsSecondsFromBytes()
{
    joytool::PcmStats stats;
    stats.addFrame(pcm16({1, 2, 3, 4}));
    QCOMPARE(stats.frames, 1);
    QCOMPARE(stats.pcmBytes, qint64(8));
    QCOMPARE(stats.channelSamples, 2);
    QVERIFY(qAbs(stats.seconds() - 0.000125) < 1e-12);
}

void TestPcmConvert::statsRejectsBadFrameLength()
{
    joytool::PcmStats stats;
    stats.addFrame(QByteArray(3, '\0'));
    QCOMPARE(stats.frames, 0);
    QCOMPARE(stats.pcmBytes, qint64(0));
    QCOMPARE(stats.incompletePackets, 1);
    QVERIFY(!stats.isComplete());
}

QTEST_GUILESS_MAIN(TestPcmConvert)
#include "test_pcm_convert.moc"
