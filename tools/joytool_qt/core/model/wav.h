#pragma once

#include <QByteArray>
#include <QFile>
#include <QString>

/*
 * WAV 读写：录音落盘（双声道 16bit 16kHz）与播放前读头。
 * 职责：按 Python wave 模块的写法先写 44 字节 PCM 头、边收边追加帧、关闭时回填 RIFF 与 data 长度；
 *       读文件时解析头字段，缺块或长度不符时报错，data 块被截断时按真实可读长度返回。
 * 线程：只在录音线程或界面线程里用，不做跨线程共享，不自己加锁。
 * 数据流向（箭头向右表示数据传递）：
 *   PCM 帧 ─► WavWriter::writeFrames ─► 文件 ─► close 回填长度
 *   文件 ─► WavReader::open ─► WavInfo ─► readPcmData ─► 单声道 16bit 采样
 * 依据：audio_record_controller.py:1080-1083（写头参数）、1162（追加帧）、
 *       audio_record_controller.py:1309-1317（读头字段）。
 * 依赖：只用 QtCore。
 */

namespace joytool
{

/* WAV 头解析结果，字段对应 Python wave 的 getnchannels/getsampwidth/getframerate/getnframes */
struct WavInfo
{
    int channels = 0;          /* 声道数 */
    int sampleWidth = 0;       /* 每个采样点字节数，2 表示 16bit */
    int sampleRate = 0;        /* 采样率 Hz */
    int audioFormat = 0;       /* 1 表示未压缩 PCM，0xFFFE 表示 WAVE_FORMAT_EXTENSIBLE */
    qint64 dataBytes = 0;      /* data 块声明长度（字节） */
    qint64 availableBytes = 0; /* 文件里真实可读的 data 字节数 */
    bool isTruncated = false;  /* data 块声明长度大于文件实际长度 */
};

class WavWriter
{
public:
    WavWriter();

    /* 建文件并先写 44 字节头，长度字段先写 0 */
    bool open(const QString &path, int sampleRate, int channels, int sampleWidth, QString *error);
    /* 追加一块 PCM 原始字节，writtenFrames 回传本次写入的帧数 */
    bool writeFrames(const QByteArray &pcm, int *writtenFrames, QString *error);
    /* 回填 RIFF 与 data 长度后关文件，重复调用直接成功 */
    bool close(QString *error);

    bool isOpen() const;
    qint64 dataBytes() const;
    int frameCount() const;
    int channels() const;
    int sampleWidth() const;
    int sampleRate() const;

private:
    /* 按当前 dataWritten 重写 44 字节头 */
    bool writeHeader(QString *error);

    QFile file;               /* 正在写的 WAV 文件 */
    int channelCount = 0;     /* 声道数，写头与算帧数用 */
    int sampleWidthBytes = 0; /* 每个采样点字节数 */
    int sampleRateHz = 0;     /* 采样率 Hz */
    qint64 dataWritten = 0;   /* 已写入的 data 字节数 */
    bool opened = false;      /* 文件是否处于可写状态 */
};

class WavReader
{
public:
    /* 打开并解析头；不是 RIFF/WAVE、缺 fmt 或 data 块、fmt 块过短时返回 false */
    bool open(const QString &path, QString *error);
    WavInfo info() const;
    /* 读 data 块样本字节；被截断的文件返回真实可读部分 */
    QByteArray readPcmData(QString *error);

private:
    /* 打开文件并清掉上一次的解析结果 */
    bool openFile(const QString &path, QString *error);
    /* 读开头 12 字节，确认 RIFF 与 WAVE 标记 */
    bool readRiffTag(QString *error);
    /* 逐个块扫描到文件尾，取 fmt 与 data */
    bool readChunks(QString *error);
    /* 读并解析 fmt 块，成功时把 hasFmt 置真 */
    bool readFmtChunk(qint64 chunkSize, bool *hasFmt, QString *error);
    /* 记 data 块位置与声明长度，把读位置移到块尾 */
    void noteDataChunk(qint64 chunkSize);
    /* 算可读字节数与截断标记 */
    void finishHeader();

    QFile file;            /* 正在读的 WAV 文件 */
    WavInfo header;        /* 已解析出的头信息 */
    qint64 dataOffset = 0; /* data 块数据在文件里的起始位置，0 表示还没找到 */
};

} // namespace joytool
