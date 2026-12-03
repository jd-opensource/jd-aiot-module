#pragma once

#include <QByteArray>
#include <QList>

/*
 * PCM 换算：设备四声道裸 PCM 抽两路、双声道混单声道、整数线性插值重采样、音量曲线 dB 与录音质量统计。
 * 职责：只做数值换算与计数，不碰文件、界面与线程。
 * 线程：纯函数与只含计数的小对象，由 PCM 消费线程单独持有，不共享、不加锁。
 * 数据流向（箭头向右表示数据传递）：
 *   设备 4ch 裸 PCM ─► extractStereoFromWire ─► 2ch 交织 ─► WavWriter::writeFrames
 *   2ch 交织 ─► PcmStats::addFrame ─► 峰值/均方根/削波/完整性
 *   单声道采样 ─► resampleLinear ─► 16kHz 单声道 ─► WAV 头
 * 依据：audio_record_controller.py:1134-1191（抽声道与统计）、audio_record_controller.py:1252-1268（完整性）、
 *       audio_record_controller.py:1358-1420（重采样）、serial_page.py:1616-1660（音量曲线 dB）。
 * 依赖：只用 QtCore。
 */

namespace joytool
{

/* 设备线路 PCM 的固定参数（audio_record_controller.py:50-60） */
constexpr int kWireChannels = 4;    /* 线路上交织的声道数 */
constexpr int kWireSampleBytes = 2; /* 线路每个采样点字节数 */
constexpr int kSampleRate = 16000;  /* 录音与播放采样率 */
constexpr int kSampleWidth = 2;     /* 每个采样点字节数，2 表示 16bit */
constexpr int kChannels = 2;        /* 录音文件声道数 */

/* 音量曲线类型编号（serial_page.py:755-757）：0 模组默认、1 对数、2 自定义 */
constexpr int kVolumeCurveLog = 1;
constexpr int kVolumeCurveCustom = 2;
/* 音量档位数：0~100 共 101 个 */
constexpr int kVolumeSteps = 101;

/* 从设备四声道交织 PCM 抽前两路；长度不是 8 字节整数倍时返 false 且掏空输出 */
bool extractStereoFromWire(const QByteArray &wirePcm, QByteArray *stereoPcm);
/* 双声道交织混成单声道（左右取算术平均）；尾部不满一帧的字节丢弃 */
QByteArray mixStereoToMono(const QByteArray &stereoPcm);
/* 按源码的整数线性插值重采样单声道 16bit；采样率相同则原样返回 */
QByteArray resampleLinear(const QByteArray &monoPcm16, int sourceRate, int targetRate);
/* 音量曲线 0~100 档位的 dB 值，长度 101，档位 0 固定 -70dB；类型非 1/2 返回空表 */
QList<double> volumeCurveDbPoints(int curveType, const QList<int> &hundredthsDb);

/* 录音质量统计：帧数、字节数、不完整包、序号缺失、各声道峰值/平方和/削波、完整性 */
struct PcmStats
{
    int frames = 0;                /* 已落盘的完整包数 */
    qint64 pcmBytes = 0;           /* 已落盘的 PCM 字节数 */
    int incompletePackets = 0;     /* 长度不合规或没写成文件的包数 */
    int sequenceGaps = 0;          /* 设备上报的序号缺失总数 */
    int channelSamples = 0;        /* 每个声道累计样本数 */
    int peaks[2] = {0, 0};         /* 两声道绝对峰值 */
    qint64 squareSums[2] = {0, 0}; /* 两声道样本平方和 */
    int clipCounts[2] = {0, 0};    /* 两声道削波样本数 */
    int deviceQueueDrops = 0;      /* 设备上报的队列丢弃数 */
    int deviceWsErrors = 0;        /* 设备上报的 WS 发送错误数 */
    bool aborted = false;          /* 本轮是否异常中止 */

    void reset();
    /* 记一次丢包：不完整包 +1 */
    void countIncomplete();
    /* 记一帧已落盘的双声道 PCM；长度不合规时按丢包处理 */
    void addFrame(const QByteArray &stereoPcm);
    /* 完整性判定（FB-361） */
    bool isComplete() const;
    /* 声道均方根，按累计样本数折算 */
    double rms(int channel) const;
    /* 录音秒数，按 16000×2×2 折算 */
    double seconds() const;
};

} // namespace joytool
