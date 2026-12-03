#include "model/pcm.h"

#include <cmath>

namespace
{
const double kSilenceDb = -70.0;    /* 档位0 是静音，图上按可显示的最低电平记 */
const double kDbScale = 100.0;      /* 曲线参数以 dB×100 存储 */
const int kClipThreshold = 32767;   /* 绝对值到该值就算削波（audio_record_controller.py:1188） */
const int kCustomPoints = 11;       /* 自定义曲线的采样点个数 */
const int kVolumeLogSteps = 99;     /* 对数曲线归一化用的档位数 100-1 */

/* 读一个小端有符号 16 位样本；越界返回 0 */
qint16 readSample(const QByteArray &pcm, int offset)
{
    if (offset < 0 || offset + joytool::kSampleWidth > pcm.size())
    {
        return 0;
    }
    const quint16 low = quint8(pcm.at(offset));
    const quint16 high = quint8(pcm.at(offset + 1));
    return qint16(low | (high << 8));
}

/* 取指定样本下标处的样本值，按样本下标乘字节宽定位 */
qint64 sampleValue(const QByteArray &pcm, qint64 index)
{
    return readSample(pcm, int(index * joytool::kSampleWidth));
}

/* 追加一个小端有符号 16 位样本 */
void appendSample(QByteArray *pcm, qint16 value)
{
    const quint16 raw = quint16(value);
    pcm->append(char(raw & 0xFF));
    pcm->append(char((raw >> 8) & 0xFF));
}

/* 与 Python 整除一致的向下取整除法，负数结果也向下取整 */
qint64 floorDivide(qint64 numerator, qint64 denominator)
{
    const qint64 quotient = numerator / denominator;
    const bool hasRemainder = (numerator % denominator) != 0;
    if (hasRemainder && ((numerator < 0) != (denominator < 0)))
    {
        return quotient - 1;
    }
    return quotient;
}

/* 取一帧左右声道的算术平均，用于混成单声道 */
qint16 averageFrame(const QByteArray &pcm, int offset)
{
    const int left = readSample(pcm, offset);
    const int right = readSample(pcm, offset + joytool::kSampleWidth);
    return qint16((left + right) / 2);
}

/* 累加一个采样点上两声道的峰值、平方和与削波计数 */
void accumulateSample(joytool::PcmStats *stats, qint16 left, qint16 right)
{
    const int values[joytool::kChannels] = {left, right};
    for (int channel = 0; channel < joytool::kChannels; ++channel)
    {
        const int magnitude = qAbs(values[channel]);
        stats->peaks[channel] = qMax(stats->peaks[channel], magnitude);
        stats->squareSums[channel] += qint64(values[channel]) * values[channel];
        if (magnitude >= kClipThreshold)
        {
            stats->clipCounts[channel] += 1;
        }
    }
}

/* 对数曲线一档的 dB：归一化档位后按 log1p 插值，最高档直接取上限 */
double logCurvePoint(const QList<int> &hundredthsDb, int volume)
{
    const double maxDb = hundredthsDb.at(0) / kDbScale;
    const double minDb = hundredthsDb.at(1) / kDbScale;
    const double k = hundredthsDb.at(2) / kDbScale;
    const double t = (volume - 1) / double(kVolumeLogSteps);
    const double f = k <= 0.0 ? t : std::log1p(k * t) / std::log1p(k);
    return minDb + f * (maxDb - minDb);
}

/* 自定义曲线一档的 dB：每 10 档一段，在相邻采样点之间线性插值 */
double customCurvePoint(const QList<int> &hundredthsDb, int volume)
{
    const int segment = volume / 10;
    if (segment >= kCustomPoints - 1)
    {
        return hundredthsDb.at(kCustomPoints - 1) / kDbScale;
    }
    const int startVolume = segment == 0 ? 1 : segment * 10;
    const int endVolume = (segment + 1) * 10;
    const double startDb = hundredthsDb.at(segment) / kDbScale;
    const double endDb = hundredthsDb.at(segment + 1) / kDbScale;
    return startDb + (endDb - startDb) * (volume - startVolume) / (endVolume - startVolume);
}

/* 算一个音量档位的 dB；volume 取 1~100 */
double curvePoint(int curveType, const QList<int> &hundredthsDb, int volume)
{
    if (curveType == joytool::kVolumeCurveLog)
    {
        if (hundredthsDb.size() < 3 || volume >= joytool::kVolumeSteps - 1)
        {
            return hundredthsDb.isEmpty() ? 0.0 : hundredthsDb.at(0) / kDbScale;
        }
        return logCurvePoint(hundredthsDb, volume);
    }
    if (hundredthsDb.size() < kCustomPoints)
    {
        return 0.0;
    }
    return customCurvePoint(hundredthsDb, volume);
}

/* 按源码的整数线性插值取第 index 个目标样本 */
qint16 interpolateSample(const QByteArray &pcm, qint64 index, int sourceRate, int targetRate,
                         int sourceCount)
{
    const qint64 position = index * sourceRate;
    const qint64 left = qMin(position / targetRate, qint64(sourceCount - 1));
    const qint64 right = qMin(left + 1, qint64(sourceCount - 1));
    const qint64 fraction = position % targetRate;
    const qint64 weighted = sampleValue(pcm, left) * (targetRate - fraction)
                            + sampleValue(pcm, right) * fraction;
    return qint16(floorDivide(weighted, targetRate));
}
} // namespace

namespace joytool
{

/*
 * 从设备四声道交织 PCM 抽前两路。
 * 参数：wirePcm 是设备发来的 16kHz/16bit/四声道交织裸 PCM；stereoPcm 接收抽出的双声道交织 PCM。
 * 返回：true 表示抽取完成；false 表示包为空或长度不是 8 字节整数倍（调用方按丢包计数）。
 * 每 8 字节采样组取前 4 字节（第 1 路原声、第 2 路 AEC 参考/输出），后两路补零声道丢弃。
 */
bool extractStereoFromWire(const QByteArray &wirePcm, QByteArray *stereoPcm)
{
    if (stereoPcm == nullptr)
    {
        return false;
    }
    stereoPcm->clear();
    const int wireBlock = kWireChannels * kWireSampleBytes;
    if (wirePcm.isEmpty() || wirePcm.size() % wireBlock != 0)
    {
        return false;
    }
    const int targetBlock = kChannels * kSampleWidth;
    stereoPcm->reserve(wirePcm.size() * kChannels / kWireChannels);
    for (int offset = 0; offset < wirePcm.size(); offset += wireBlock)
    {
        stereoPcm->append(wirePcm.constData() + offset, targetBlock);
    }
    return true;
}

/*
 * 双声道交织混成单声道。
 * 参数：stereoPcm 是双声道交织 16bit PCM；尾部不满一帧的字节直接丢弃。
 * 返回：单声道交织 16bit PCM，每帧取左右两个样本的算术平均。
 * 说明：Python 源码没有双→单混音路径（录音固定双声道、播放只接受单声道），
 *       本函数是接口要求的通用换算，未在源码中找到对应实现，属未确认行为。
 */
QByteArray mixStereoToMono(const QByteArray &stereoPcm)
{
    const int blockAlign = kChannels * kSampleWidth;
    const int frameCount = stereoPcm.size() / blockAlign;
    QByteArray mono;
    mono.reserve(frameCount * kSampleWidth);
    for (int frame = 0; frame < frameCount; ++frame)
    {
        appendSample(&mono, averageFrame(stereoPcm, frame * blockAlign));
    }
    return mono;
}

/*
 * 整数线性插值重采样。
 * 参数：monoPcm16 是单声道 16bit 小端 PCM；sourceRate 源采样率；targetRate 目标采样率。
 * 返回：重采样后的单声道 PCM；采样率非法或源为空时返回空数组。
 * 输出样本数按 源样本数×目标采样率/源采样率 四舍五入（与 Python round 同规则，五取偶）。
 */
QByteArray resampleLinear(const QByteArray &monoPcm16, int sourceRate, int targetRate)
{
    const int sourceCount = monoPcm16.size() / kSampleWidth;
    if (sourceRate <= 0 || targetRate <= 0 || sourceCount <= 0)
    {
        return QByteArray();
    }
    if (sourceRate == targetRate)
    {
        return monoPcm16.left(sourceCount * kSampleWidth);
    }
    const qint64 outputCount =
        qint64(std::nearbyint(double(sourceCount) * targetRate / sourceRate));
    QByteArray output;
    output.reserve(int(outputCount) * kSampleWidth);
    for (qint64 index = 0; index < outputCount; ++index)
    {
        appendSample(&output, interpolateSample(monoPcm16, index, sourceRate, targetRate, sourceCount));
    }
    return output;
}

/*
 * 按曲线类型生成 0~100 档位的 dB 值。
 * 参数：curveType 是曲线类型编号（1 对数、2 自定义，其它返回空表：类型 0 用模组默认曲线不画折线）；
 *       hundredthsDb 是以 dB×100 存的参数，对数型为 最大dB/最小dB/系数K，自定义型为 11 个采样点。
 * 返回：长度 101 的 dB 列表，下标即音量档位，档位 0 固定 -70.0。
 */
QList<double> volumeCurveDbPoints(int curveType, const QList<int> &hundredthsDb)
{
    QList<double> points;
    if (curveType != kVolumeCurveLog && curveType != kVolumeCurveCustom)
    {
        return points;
    }
    points.reserve(kVolumeSteps);
    points.append(kSilenceDb);
    for (int volume = 1; volume < kVolumeSteps; ++volume)
    {
        points.append(curvePoint(curveType, hundredthsDb, volume));
    }
    return points;
}

/*
 * 清零全部统计。
 * 参数：无。
 * 返回：无。每轮录音开始时调用。
 */
void PcmStats::reset()
{
    frames = 0;
    pcmBytes = 0;
    incompletePackets = 0;
    sequenceGaps = 0;
    channelSamples = 0;
    peaks[0] = 0;
    peaks[1] = 0;
    squareSums[0] = 0;
    squareSums[1] = 0;
    clipCounts[0] = 0;
    clipCounts[1] = 0;
    deviceQueueDrops = 0;
    deviceWsErrors = 0;
    aborted = false;
}

/*
 * 记一次丢包。
 * 参数：无。
 * 返回：无。长度不合规、未在录音、文件已关闭、队列满时都走这里。
 */
void PcmStats::countIncomplete()
{
    incompletePackets += 1;
}

/*
 * 记一帧已落盘的双声道 PCM。
 * 参数：stereoPcm 是已写入文件的双声道交织 16bit 样本。
 * 返回：无。长度不合规时只加不完整包计数，不动帧数与电平统计。
 */
void PcmStats::addFrame(const QByteArray &stereoPcm)
{
    const int blockAlign = kChannels * kSampleWidth;
    if (stereoPcm.isEmpty() || stereoPcm.size() % blockAlign != 0)
    {
        countIncomplete();
        return;
    }
    const int frameCount = stereoPcm.size() / blockAlign;
    for (int frame = 0; frame < frameCount; ++frame)
    {
        const int offset = frame * blockAlign;
        accumulateSample(this, readSample(stereoPcm, offset), readSample(stereoPcm, offset + kSampleWidth));
    }
    frames += 1;
    pcmBytes += stereoPcm.size();
    channelSamples += frameCount;
}

/*
 * 判本轮录音是否完整。
 * 参数：无。
 * 返回：帧数大于 0、没有异常中止、序号无缺失、无丢包、设备无队列丢弃与 WS 错误时返回 true。
 */
bool PcmStats::isComplete() const
{
    const bool hasData = frames > 0 && !aborted;
    const bool noLocalLoss = sequenceGaps == 0 && incompletePackets == 0;
    const bool noDeviceLoss = deviceQueueDrops == 0 && deviceWsErrors == 0;
    return hasData && noLocalLoss && noDeviceLoss;
}

/*
 * 读某声道的均方根电平。
 * 参数：channel 是 0 起的声道下标，超出范围返回 0。
 * 返回：该声道样本平方和除以累计样本数再开方；没有样本时为 0。
 */
double PcmStats::rms(int channel) const
{
    if (channel < 0 || channel >= kChannels || channelSamples <= 0)
    {
        return 0.0;
    }
    return std::sqrt(double(squareSums[channel]) / channelSamples);
}

/*
 * 读录音秒数。
 * 参数：无。
 * 返回：已落盘字节数除以 16000×2×2。
 */
double PcmStats::seconds() const
{
    const int bytesPerSecond = kSampleRate * kSampleWidth * kChannels;
    return double(pcmBytes) / bytesPerSecond;
}

} // namespace joytool
