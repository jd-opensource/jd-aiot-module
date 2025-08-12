/**
 * @file g727_codec.h
 * @brief G.727 ADPCM音频编解码器实现
 * 
 * 支持16KHz采样率，16位单通道音频的G.727压缩与解压缩
 * G.727是ITU-T标准的自适应差分脉冲编码调制(ADPCM)算法
 */

#ifndef G727_CODEC_H
#define G727_CODEC_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * G.727编解码器错误码
 */
typedef enum {
    G727_SUCCESS = 0,           /**< 成功 */
    G727_ERROR_NULL_POINTER,    /**< 空指针错误 */
    G727_ERROR_INVALID_PARAM,   /**< 无效参数 */
    G727_ERROR_BUFFER_TOO_SMALL /**< 缓冲区太小 */
} g727_error_t;

/**
 * G.727编码器状态结构
 */
typedef struct {
    int16_t sr0, sr1;          /**< 信号寄存器 */
    int16_t a1, a2;            /**< 预测系数 */
    int16_t b1, b2, b3, b4, b5, b6; /**< 零点预测系数 */
    int16_t dq1, dq2, dq3, dq4, dq5, dq6; /**< 量化差分信号延迟 */
    int16_t pk1, pk2;          /**< 符号位 */
    int16_t ylint;             /**< 积分器输出 */
    int16_t yu;                /**< 快速比例因子 */
    int16_t yl;                /**< 慢速比例因子 */
    int16_t dms, dml;          /**< 短期和长期平均值 */
    int16_t ap;                /**< 速度控制参数 */
    int16_t td;                /**< 音调检测器 */
    int16_t se, sez, sei;      /**< 信号估计值 */
} g727_encoder_state_t;

/**
 * G.727解码器状态结构
 */
typedef struct {
    int16_t sr0, sr1;          /**< 信号寄存器 */
    int16_t a1, a2;            /**< 预测系数 */
    int16_t b1, b2, b3, b4, b5, b6; /**< 零点预测系数 */
    int16_t dq1, dq2, dq3, dq4, dq5, dq6; /**< 量化差分信号延迟 */
    int16_t pk1, pk2;          /**< 符号位 */
    int16_t ylint;             /**< 积分器输出 */
    int16_t yu;                /**< 快速比例因子 */
    int16_t yl;                /**< 慢速比例因子 */
    int16_t dms, dml;          /**< 短期和长期平均值 */
    int16_t ap;                /**< 速度控制参数 */
    int16_t td;                /**< 音调检测器 */
    int16_t se, sez, sei;      /**< 信号估计值 */
} g727_decoder_state_t;

/**
 * 初始化G.727编码器
 * 
 * @param encoder 编码器状态结构指针
 * @return 错误码
 */
g727_error_t g727_encoder_init(g727_encoder_state_t *encoder);

/**
 * 初始化G.727解码器
 * 
 * @param decoder 解码器状态结构指针
 * @return 错误码
 */
g727_error_t g727_decoder_init(g727_decoder_state_t *decoder);

/**
 * G.727编码单个样本
 * 
 * @param encoder 编码器状态
 * @param pcm_sample 16位PCM输入样本
 * @return 4位ADPCM编码值
 */
uint8_t g727_encode_sample(g727_encoder_state_t *encoder, int16_t pcm_sample);

/**
 * G.727解码单个样本
 * 
 * @param decoder 解码器状态
 * @param adpcm_sample 4位ADPCM输入样本
 * @return 16位PCM解码值
 */
int16_t g727_decode_sample(g727_decoder_state_t *decoder, uint8_t adpcm_sample);

/**
 * G.727批量编码
 * 
 * @param encoder 编码器状态
 * @param pcm_data 16位PCM输入数据
 * @param pcm_samples PCM样本数量
 * @param adpcm_data ADPCM输出缓冲区
 * @param adpcm_buffer_size ADPCM缓冲区大小
 * @param encoded_bytes 实际编码的字节数
 * @return 错误码
 */
g727_error_t g727_encode(g727_encoder_state_t *encoder,
                        const int16_t *pcm_data,
                        size_t pcm_samples,
                        uint8_t *adpcm_data,
                        size_t adpcm_buffer_size,
                        size_t *encoded_bytes);

/**
 * G.727批量解码
 * 
 * @param decoder 解码器状态
 * @param adpcm_data ADPCM输入数据
 * @param adpcm_bytes ADPCM数据字节数
 * @param pcm_data 16位PCM输出缓冲区
 * @param pcm_buffer_samples PCM缓冲区样本数
 * @param decoded_samples 实际解码的样本数
 * @return 错误码
 */
g727_error_t g727_decode(g727_decoder_state_t *decoder,
                        const uint8_t *adpcm_data,
                        size_t adpcm_bytes,
                        int16_t *pcm_data,
                        size_t pcm_buffer_samples,
                        size_t *decoded_samples);

/**
 * 重置编码器状态
 * 
 * @param encoder 编码器状态
 * @return 错误码
 */
g727_error_t g727_encoder_reset(g727_encoder_state_t *encoder);

/**
 * 重置解码器状态
 * 
 * @param decoder 解码器状态
 * @return 错误码
 */
g727_error_t g727_decoder_reset(g727_decoder_state_t *decoder);

/**
 * 获取压缩比信息
 * 
 * @param pcm_samples PCM样本数
 * @return 压缩后的字节数
 */
size_t g727_get_compressed_size(size_t pcm_samples);

/**
 * 获取解压缩后的样本数
 * 
 * @param adpcm_bytes ADPCM字节数
 * @return PCM样本数
 */
size_t g727_get_decompressed_samples(size_t adpcm_bytes);

#ifdef __cplusplus
}
#endif

#endif /* G727_CODEC_H */