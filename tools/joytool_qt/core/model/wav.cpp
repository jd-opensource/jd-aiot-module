#include "model/wav.h"

namespace
{
const int kRiffTagBytes = 12;                 /* "RIFF" + 长度 + "WAVE" 共 12 字节 */
const int kChunkHeadBytes = 8;                /* 块头：4 字节块名 + 4 字节小端长度 */
const int kRiffHeaderBytes = 44;              /* 标准 PCM WAV 头总长度 */
const int kFmtFieldBytes = 16;                /* fmt 块最少 16 字节 */
const quint16 kWaveFormatPcm = 1;             /* 未压缩 PCM */
const quint16 kWaveFormatExtensible = 0xFFFE; /* 扩展格式，Python wave 也按未压缩处理 */

/* 报告错误；error 为空表示调用方不关心原因 */
void setError(QString *error, const QString &text)
{
    if (error != nullptr)
    {
        *error = text;
    }
}

/* 在 buf 尾部追加 16 位小端数 */
void appendLe16(QByteArray &buf, quint16 value)
{
    buf.append(char(value & 0xFF));
    buf.append(char((value >> 8) & 0xFF));
}

/* 在 buf 尾部追加 32 位小端数 */
void appendLe32(QByteArray &buf, quint32 value)
{
    appendLe16(buf, quint16(value & 0xFFFF));
    appendLe16(buf, quint16((value >> 16) & 0xFFFF));
}

/* 从 buf 第 offset 字节读 16 位小端数；越界返回 0 */
quint16 readLe16(const QByteArray &buf, int offset)
{
    if (offset < 0 || offset + 2 > buf.size())
    {
        return 0;
    }
    return quint16(quint8(buf.at(offset)) | (quint16(quint8(buf.at(offset + 1))) << 8));
}

/* 从 buf 第 offset 字节读 32 位小端数；越界返回 0 */
quint32 readLe32(const QByteArray &buf, int offset)
{
    return quint32(readLe16(buf, offset)) | (quint32(readLe16(buf, offset + 2)) << 16);
}

/* 拼 44 字节 PCM 头：RIFF 长度 = 36 + data 字节数，fmt 块固定 16 字节 */
QByteArray buildHeader(int sampleRate, int channels, int sampleWidth, qint64 dataBytes)
{
    const int blockAlign = channels * sampleWidth; /* 一帧字节数，写进 blockAlign 字段 */
    const quint32 dataSize = quint32(dataBytes);
    QByteArray header;
    header.reserve(kRiffHeaderBytes);
    header.append(QByteArrayLiteral("RIFF"));
    appendLe32(header, 36 + dataSize);
    header.append(QByteArrayLiteral("WAVE"));
    header.append(QByteArrayLiteral("fmt "));
    appendLe32(header, kFmtFieldBytes);
    appendLe16(header, kWaveFormatPcm);
    appendLe16(header, quint16(channels));
    appendLe32(header, quint32(sampleRate));
    appendLe32(header, quint32(sampleRate) * quint32(blockAlign));
    appendLe16(header, quint16(blockAlign));
    appendLe16(header, quint16(sampleWidth * 8));
    header.append(QByteArrayLiteral("data"));
    appendLe32(header, dataSize);
    return header;
}

/* 解析 fmt 块内容；长度不足、格式不是 PCM、声道或采样率非法时返回 false */
bool parseFmtChunk(const QByteArray &payload, joytool::WavInfo *info, QString *error)
{
    if (payload.size() < kFmtFieldBytes)
    {
        setError(error, QStringLiteral("WAV fmt 块长度不足"));
        return false;
    }
    info->audioFormat = readLe16(payload, 0);
    info->channels = readLe16(payload, 2);
    info->sampleRate = int(readLe32(payload, 4));
    const int blockAlign = readLe16(payload, 12);
    const int bitsPerSample = readLe16(payload, 14);
    if (info->audioFormat != kWaveFormatPcm && info->audioFormat != kWaveFormatExtensible)
    {
        setError(error, QStringLiteral("WAV 不是未压缩 PCM"));
        return false;
    }
    if (info->channels <= 0 || info->sampleRate <= 0)
    {
        setError(error, QStringLiteral("WAV 声道数或采样率无效"));
        return false;
    }
    /* 位宽优先按 bits 折算；bits 为 0 的旧文件按 blockAlign/声道数折算（与 Python wave 相同） */
    info->sampleWidth = bitsPerSample > 0 ? (bitsPerSample + 7) / 8 : blockAlign / info->channels;
    return true;
}
} // namespace

namespace joytool
{

/*
 * 构造写入器。
 * 参数：无。
 * 返回：无。open 之前文件不可写。
 */
WavWriter::WavWriter() = default;

/*
 * 建文件并写 44 字节头。
 * 参数：path 是输出文件路径；sampleRate 采样率 Hz；channels 声道数；
 *       sampleWidth 每个采样点字节数；error 非空时回传失败原因。
 * 返回：true 建成功且头已写出；false 参数非法或文件打不开。
 * 头里的 RIFF 与 data 长度先写 0，close 时按实际写入字节回填。
 */
bool WavWriter::open(const QString &path, int sampleRate, int channels, int sampleWidth, QString *error)
{
    if (opened)
    {
        close(nullptr);
    }
    if (sampleRate <= 0 || channels <= 0 || sampleWidth < 1 || sampleWidth > 4)
    {
        setError(error, QStringLiteral("WAV 参数无效"));
        return false;
    }
    file.setFileName(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        setError(error, QStringLiteral("无法写入 WAV: ") + file.errorString());
        return false;
    }
    sampleRateHz = sampleRate;
    channelCount = channels;
    sampleWidthBytes = sampleWidth;
    dataWritten = 0;
    opened = true;
    if (!writeHeader(error))
    {
        file.close();
        opened = false;
        return false;
    }
    return true;
}

/*
 * 按当前已写字节重写 44 字节头。
 * 参数：error 非空时回传失败原因。
 * 返回：true 表示头写成功。
 */
bool WavWriter::writeHeader(QString *error)
{
    const QByteArray header = buildHeader(sampleRateHz, channelCount, sampleWidthBytes, dataWritten);
    if (!file.seek(0))
    {
        setError(error, QStringLiteral("WAV 头定位失败"));
        return false;
    }
    if (file.write(header) != header.size())
    {
        setError(error, QStringLiteral("WAV 头写入失败: ") + file.errorString());
        return false;
    }
    return true;
}

/*
 * 追加一块 PCM 原始字节。
 * 参数：pcm 是交织 PCM 字节；writtenFrames 非空时回传本次写入帧数；error 非空时回传失败原因。
 * 返回：true 写成功（空块也算成功，帧数回传 0）；false 文件未打开或写失败。
 */
bool WavWriter::writeFrames(const QByteArray &pcm, int *writtenFrames, QString *error)
{
    if (!opened)
    {
        setError(error, QStringLiteral("WAV 文件未打开"));
        return false;
    }
    if (writtenFrames != nullptr)
    {
        *writtenFrames = 0;
    }
    if (pcm.isEmpty())
    {
        return true;
    }
    if (file.write(pcm) != pcm.size())
    {
        setError(error, QStringLiteral("PCM 写入失败: ") + file.errorString());
        return false;
    }
    dataWritten += pcm.size();
    if (writtenFrames != nullptr)
    {
        *writtenFrames = int(pcm.size() / (channelCount * sampleWidthBytes));
    }
    return true;
}

/*
 * 回填长度并关闭文件。
 * 参数：error 非空时回传失败原因。
 * 返回：true 表示头已回填且文件已关；重复调用直接返回 true。
 */
bool WavWriter::close(QString *error)
{
    if (!opened)
    {
        return true;
    }
    const bool headerOk = writeHeader(error);
    file.flush();
    file.close();
    opened = false;
    return headerOk;
}

/*
 * 判断是否处于可写状态。
 * 参数：无。
 * 返回：true 表示 open 已成功且还没 close。
 */
bool WavWriter::isOpen() const
{
    return opened;
}

/*
 * 读已写 data 字节数。
 * 参数：无。
 * 返回：追加过的 PCM 字节总数。
 */
qint64 WavWriter::dataBytes() const
{
    return dataWritten;
}

/*
 * 读已写帧数。
 * 参数：无。
 * 返回：dataWritten 除以一帧字节数的整数结果；没打开时为 0。
 */
int WavWriter::frameCount() const
{
    const int blockAlign = channelCount * sampleWidthBytes;
    if (blockAlign <= 0)
    {
        return 0;
    }
    return int(dataWritten / blockAlign);
}

/*
 * 读声道数。
 * 参数：无。
 * 返回：写入头里的声道数，未打开时为 0。
 */
int WavWriter::channels() const
{
    return channelCount;
}

/*
 * 读采样点字节数。
 * 参数：无。
 * 返回：写入头里的位宽字节数，未打开时为 0。
 */
int WavWriter::sampleWidth() const
{
    return sampleWidthBytes;
}

/*
 * 读采样率。
 * 参数：无。
 * 返回：写入头里的采样率 Hz，未打开时为 0。
 */
int WavWriter::sampleRate() const
{
    return sampleRateHz;
}

/*
 * 打开并解析 WAV 头。
 * 参数：path 是要读的文件路径；error 非空时回传失败原因。
 * 返回：true 表示 RIFF/WAVE 正确、fmt 与 data 块都在；false 其余情况。
 */
bool WavReader::open(const QString &path, QString *error)
{
    if (!openFile(path, error) || !readRiffTag(error) || !readChunks(error))
    {
        file.close();
        return false;
    }
    finishHeader();
    return true;
}

/*
 * 打开文件并清掉上一次的解析结果。
 * 参数：path 文件路径；error 非空时回传失败原因。
 * 返回：true 表示文件已打开。
 */
bool WavReader::openFile(const QString &path, QString *error)
{
    header = WavInfo();
    dataOffset = 0;
    if (file.isOpen())
    {
        file.close();
    }
    file.setFileName(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        setError(error, QStringLiteral("无法打开 WAV 文件: ") + file.errorString());
        return false;
    }
    return true;
}

/*
 * 读开头 12 字节并确认是 RIFF/WAVE。
 * 参数：error 非空时回传失败原因。
 * 返回：true 表示两处标记都对。
 */
bool WavReader::readRiffTag(QString *error)
{
    const QByteArray riff = file.read(kRiffTagBytes);
    const bool isWave = riff.size() == kRiffTagBytes
                        && riff.startsWith(QByteArrayLiteral("RIFF"))
                        && riff.mid(8, 4) == QByteArrayLiteral("WAVE");
    if (!isWave)
    {
        setError(error, QStringLiteral("不是 WAV 文件"));
        return false;
    }
    return true;
}

/*
 * 逐个块扫描到文件尾，取出 fmt 与 data。
 * 参数：error 非空时回传失败原因。
 * 返回：true 表示 fmt 与 data 都找到；false 表示缺块或 fmt 不合法。
 */
bool WavReader::readChunks(QString *error)
{
    bool hasFmt = false;
    QByteArray chunkHead = file.read(kChunkHeadBytes);
    while (chunkHead.size() == kChunkHeadBytes)
    {
        const QByteArray chunkId = chunkHead.left(4);
        const qint64 chunkSize = readLe32(chunkHead, 4);
        const bool isFmt = chunkId == QByteArrayLiteral("fmt ");
        if (isFmt && !readFmtChunk(chunkSize, &hasFmt, error))
        {
            return false;
        }
        if (!isFmt)
        {
            noteDataChunk(chunkSize);
        }
        if (chunkSize % 2 == 1)
        {
            file.seek(file.pos() + 1); /* RIFF 奇数长度块后有一个补齐字节 */
        }
        chunkHead = file.read(kChunkHeadBytes);
    }
    if (!hasFmt || dataOffset == 0)
    {
        setError(error, QStringLiteral("WAV 缺 fmt 或 data 块"));
        return false;
    }
    return true;
}

/*
 * 读并解析一个 fmt 块。
 * 参数：chunkSize 块声明长度；hasFmt 成功时置真；error 非空时回传失败原因。
 * 返回：true 表示块内容解析通过。
 */
bool WavReader::readFmtChunk(qint64 chunkSize, bool *hasFmt, QString *error)
{
    const QByteArray payload = file.read(chunkSize);
    if (!parseFmtChunk(payload, &header, error))
    {
        return false;
    }
    *hasFmt = true;
    return true;
}

/*
 * 记录 data 块位置与声明长度，并跳过块内容。
 * 参数：chunkSize 块声明长度。
 * 返回：无。只认第一个 data 块，后出现的按普通块跳过。
 */
void WavReader::noteDataChunk(qint64 chunkSize)
{
    const qint64 payloadPos = file.pos();
    if (dataOffset == 0)
    {
        dataOffset = payloadPos;
        header.dataBytes = chunkSize;
    }
    file.seek(payloadPos + chunkSize);
}

/*
 * 算可读字节数与截断标记。
 * 参数：无。
 * 返回：无。data 块声明长度大于文件剩余字节时标记截断。
 */
void WavReader::finishHeader()
{
    const qint64 remaining = qMax<qint64>(0, file.size() - dataOffset);
    header.availableBytes = qMin(header.dataBytes, remaining);
    header.isTruncated = header.availableBytes < header.dataBytes;
}

/*
 * 读已解析的头信息。
 * 参数：无。
 * 返回：最近一次 open 成功时的头字段。
 */
WavInfo WavReader::info() const
{
    return header;
}

/*
 * 读 data 块的样本字节。
 * 参数：error 非空时回传读取问题。
 * 返回：真实可读的 data 字节；文件被截断时只返回文件里存在的部分。
 */
QByteArray WavReader::readPcmData(QString *error)
{
    if (!file.isOpen() || dataOffset == 0)
    {
        setError(error, QStringLiteral("WAV 未打开或没有 data 块"));
        return QByteArray();
    }
    if (!file.seek(dataOffset))
    {
        setError(error, QStringLiteral("定位 WAV data 块失败"));
        return QByteArray();
    }
    const QByteArray data = file.read(header.availableBytes);
    if (data.size() != header.availableBytes)
    {
        setError(error, QStringLiteral("WAV 数据读取不完整"));
    }
    return data;
}

} // namespace joytool
