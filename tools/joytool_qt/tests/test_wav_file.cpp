#include "model/wav.h"

#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace
{
/* 按字段拼 44 字节 PCM 头，测试里造坏文件、缺块文件与截断文件用 */
QByteArray makeHeader(quint16 audioFormat, quint16 channels, quint32 sampleRate, quint32 dataBytes)
{
    QByteArray header(44, '\0');
    header.replace(0, 4, QByteArrayLiteral("RIFF"));
    header[4] = char((36 + dataBytes) & 0xFF);
    header[5] = char(((36 + dataBytes) >> 8) & 0xFF);
    header[6] = char(((36 + dataBytes) >> 16) & 0xFF);
    header[7] = char(((36 + dataBytes) >> 24) & 0xFF);
    header.replace(8, 4, QByteArrayLiteral("WAVE"));
    header.replace(12, 4, QByteArrayLiteral("fmt "));
    header[16] = 16;
    header.replace(20, 2, QByteArray(2, '\0'));
    header[20] = char(audioFormat & 0xFF);
    header[21] = char((audioFormat >> 8) & 0xFF);
    header[22] = char(channels & 0xFF);
    header[23] = char((channels >> 8) & 0xFF);
    const quint32 byteRate = sampleRate * channels * 2;
    header[24] = char(sampleRate & 0xFF);
    header[25] = char((sampleRate >> 8) & 0xFF);
    header[26] = char((sampleRate >> 16) & 0xFF);
    header[27] = char((sampleRate >> 24) & 0xFF);
    header[28] = char(byteRate & 0xFF);
    header[29] = char((byteRate >> 8) & 0xFF);
    header[30] = char((byteRate >> 16) & 0xFF);
    header[31] = char((byteRate >> 24) & 0xFF);
    header[32] = char((channels * 2) & 0xFF);
    header[33] = char(((channels * 2) >> 8) & 0xFF);
    header[34] = 16;
    header[35] = 0;
    header.replace(36, 4, QByteArrayLiteral("data"));
    header[40] = char(dataBytes & 0xFF);
    header[41] = char((dataBytes >> 8) & 0xFF);
    header[42] = char((dataBytes >> 16) & 0xFF);
    header[43] = char((dataBytes >> 24) & 0xFF);
    return header;
}

/* 从 buf 第 offset 字节读 16 位小端数 */
quint16 le16(const QByteArray &buf, int offset)
{
    return quint16(quint8(buf.at(offset)) | (quint16(quint8(buf.at(offset + 1))) << 8));
}

/* 从 buf 第 offset 字节读 32 位小端数 */
quint32 le32(const QByteArray &buf, int offset)
{
    return quint32(le16(buf, offset)) | (quint32(le16(buf, offset + 2)) << 16);
}

/* 往磁盘写一段原始字节，写不进去返回 false */
bool writeRawFile(const QString &path, const QByteArray &content)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        return false;
    }
    return file.write(content) == content.size();
}

/* 把整份文件读回来，读不出返回空数组 */
QByteArray readRawFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        return QByteArray();
    }
    return file.readAll();
}

/* 两帧双声道 16bit 样本：4 字节一帧 */
QByteArray twoFrames()
{
    QByteArray pcm(8, '\0');
    pcm[0] = char(0x10);
    pcm[2] = char(0x20);
    pcm[4] = char(0x30);
    pcm[6] = char(0x40);
    return pcm;
}
} // namespace

/* WAV 用例：44 字节头逐字段、追加后回填长度、读头与坏头/截断容错 */
class TestWavFile : public QObject
{
    Q_OBJECT

private slots:
    void writerHeaderFields();
    void writerBackfillsLengthOnClose();
    void readerRoundTripsPcm();
    void readerRejectsNotWave();
    void readerRejectsMissingDataChunk();
    void readerToleratesTruncatedData();
    void readerRejectsNonPcmFormat();
    void writerRejectsInvalidParams();
};

void TestWavFile::writerHeaderFields()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("rec.wav"));

    joytool::WavWriter writer;
    QString error;
    QVERIFY2(writer.open(path, 16000, 2, 2, &error), qPrintable(error));
    QVERIFY2(writer.close(&error), qPrintable(error));

    const QByteArray raw = readRawFile(path);
    QCOMPARE(raw.size(), 44);
    QCOMPARE(raw.mid(0, 4), QByteArrayLiteral("RIFF"));
    QCOMPARE(le32(raw, 4), quint32(36));
    QCOMPARE(raw.mid(8, 4), QByteArrayLiteral("WAVE"));
    QCOMPARE(raw.mid(12, 4), QByteArrayLiteral("fmt "));
    QCOMPARE(le32(raw, 16), quint32(16));
    QCOMPARE(le16(raw, 20), quint16(1));
    QCOMPARE(le16(raw, 22), quint16(2));
    QCOMPARE(le32(raw, 24), quint32(16000));
    QCOMPARE(le32(raw, 28), quint32(64000));
    QCOMPARE(le16(raw, 32), quint16(4));
    QCOMPARE(le16(raw, 34), quint16(16));
    QCOMPARE(raw.mid(36, 4), QByteArrayLiteral("data"));
    QCOMPARE(le32(raw, 40), quint32(0));
}

void TestWavFile::writerBackfillsLengthOnClose()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("rec.wav"));

    joytool::WavWriter writer;
    QString error;
    QVERIFY2(writer.open(path, 16000, 2, 2, &error), qPrintable(error));
    int frames = 0;
    QVERIFY2(writer.writeFrames(twoFrames(), &frames, &error), qPrintable(error));
    QCOMPARE(frames, 2);
    QCOMPARE(writer.dataBytes(), qint64(8));
    QCOMPARE(writer.frameCount(), 2);
    QCOMPARE(writer.channels(), 2);
    QCOMPARE(writer.sampleRate(), 16000);
    QVERIFY(writer.isOpen());
    QVERIFY2(writer.close(&error), qPrintable(error));
    QVERIFY(!writer.isOpen());
    QVERIFY2(writer.close(&error), qPrintable(error)); /* 重复关闭直接成功 */

    const QByteArray raw = readRawFile(path);
    QCOMPARE(raw.size(), 52);
    QCOMPARE(le32(raw, 4), quint32(44));
    QCOMPARE(le32(raw, 40), quint32(8));
}

void TestWavFile::readerRoundTripsPcm()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("rec.wav"));
    const QByteArray pcm = twoFrames();

    joytool::WavWriter writer;
    QString error;
    QVERIFY2(writer.open(path, 16000, 2, 2, &error), qPrintable(error));
    QVERIFY2(writer.writeFrames(pcm, nullptr, &error), qPrintable(error));
    QVERIFY2(writer.close(&error), qPrintable(error));

    joytool::WavReader reader;
    QVERIFY2(reader.open(path, &error), qPrintable(error));
    const joytool::WavInfo info = reader.info();
    QCOMPARE(info.channels, 2);
    QCOMPARE(info.sampleWidth, 2);
    QCOMPARE(info.sampleRate, 16000);
    QCOMPARE(info.audioFormat, 1);
    QCOMPARE(info.dataBytes, qint64(8));
    QCOMPARE(info.availableBytes, qint64(8));
    QVERIFY(!info.isTruncated);
    QCOMPARE(reader.readPcmData(&error), pcm);
}

void TestWavFile::readerRejectsNotWave()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("bad.wav"));
    QVERIFY(writeRawFile(path, QByteArrayLiteral("NOTAWAVEFILE")));

    joytool::WavReader reader;
    QString error;
    QVERIFY(!reader.open(path, &error));
    QVERIFY(!error.isEmpty());
}

void TestWavFile::readerRejectsMissingDataChunk()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("nofmt.wav"));
    QVERIFY(writeRawFile(path, makeHeader(1, 1, 16000, 0).left(36)));

    joytool::WavReader reader;
    QString error;
    QVERIFY(!reader.open(path, &error));
    QVERIFY(error.contains(QStringLiteral("data")));
}

void TestWavFile::readerToleratesTruncatedData()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("cut.wav"));
    QByteArray content = makeHeader(1, 1, 16000, 100);
    content.append(QByteArray(20, '\x11'));
    QVERIFY(writeRawFile(path, content));

    joytool::WavReader reader;
    QString error;
    QVERIFY2(reader.open(path, &error), qPrintable(error));
    const joytool::WavInfo info = reader.info();
    QCOMPARE(info.dataBytes, qint64(100));
    QCOMPARE(info.availableBytes, qint64(20));
    QVERIFY(info.isTruncated);
    QCOMPARE(reader.readPcmData(&error).size(), 20);
}

void TestWavFile::readerRejectsNonPcmFormat()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("float.wav"));
    QByteArray content = makeHeader(3, 1, 16000, 8);
    content.append(QByteArray(8, '\0'));
    QVERIFY(writeRawFile(path, content));

    joytool::WavReader reader;
    QString error;
    QVERIFY(!reader.open(path, &error));
    QVERIFY(error.contains(QStringLiteral("PCM")));
}

void TestWavFile::writerRejectsInvalidParams()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("bad.wav"));
    joytool::WavWriter writer;
    QString error;
    QVERIFY(!writer.open(path, 0, 2, 2, &error));
    QVERIFY(!writer.open(path, 16000, 0, 2, &error));
    QVERIFY(!writer.open(path, 16000, 2, 0, &error));
    QVERIFY(!writer.isOpen());
    QVERIFY(!writer.writeFrames(twoFrames(), nullptr, &error));
}

QTEST_GUILESS_MAIN(TestWavFile)
#include "test_wav_file.moc"
