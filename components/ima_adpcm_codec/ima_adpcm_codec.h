/**
 * @file ima_adpcm_codec.h
 * @brief IMA ADPCM音频编解码器实现
 * 
 * 支持16KHz采样率，16位单通道音频的IMA ADPCM压缩与解压缩
 * IMA ADPCM是Interactive Multimedia Association开发的自适应差分脉冲编码调制(ADPCM)算法
 */

#ifndef IMA_ADPCM_CODEC_H
#define IMA_ADPCM_CODEC_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * IMA ADPCM编解码器错误码
 */
typedef enum {
    IMA_ADPCM_SUCCESS = 0,           /**< 成功 */
    IMA_ADPCM_ERROR_NULL_POINTER,    /**< 空指针错误 */
    IMA_ADPCM_ERROR_INVALID_PARAM,   /**< 无效参数 */
    IMA_ADPCM_ERROR_BUFFER_TOO_SMALL /**< 缓冲区太小 */
} ima_adpcm_error_t;

/**
 * IMA ADPCM编码器状态结构
 */
typedef struct {
    int16_t prev_sample;    /**< 前一个样本值 */
    int8_t step_index;      /**< 步长索引 */
} ima_adpcm_encoder_state_t;

/**
 * IMA ADPCM解码器状态结构
 */
typedef struct {
    int16_t prev_sample;    /**< 前一个样本值 */
    int8_t step_index;      /**< 步长索引 */
} ima_adpcm_decoder_state_t;

/**
 * 初始化IMA ADPCM编码器
 * 
 * @param encoder 编码器状态结构指针
 * @return 错误码
 */
ima_adpcm_error_t ima_adpcm_encoder_init(ima_adpcm_encoder_state_t *encoder);

/**
 * 初始化IMA ADPCM解码器
 * 
 * @param decoder 解码器状态结构指针
 * @return 错误码
 */
ima_adpcm_error_t ima_adpcm_decoder_init(ima_adpcm_decoder_state_t *decoder);

/**
 * IMA ADPCM编码单个样本
 * 
 * @param encoder 编码器状态
 * @param pcm_sample 16位PCM输入样本
 * @return 4位ADPCM编码值
 */
uint8_t ima_adpcm_encode_sample(ima_adpcm_encoder_state_t *encoder, int16_t pcm_sample);

/**
 * IMA ADPCM解码单个样本
 * 
 * @param decoder 解码器状态
 * @param adpcm_sample 4位ADPCM输入样本
 * @return 16位PCM解码值
 */
int16_t ima_adpcm_decode_sample(ima_adpcm_decoder_state_t *decoder, uint8_t adpcm_sample);

/**
 * IMA ADPCM批量编码
 * 
 * @param encoder 编码器状态
 * @param pcm_data 16位PCM输入数据
 * @param pcm_samples PCM样本数量
 * @param adpcm_data ADPCM输出缓冲区
 * @param adpcm_buffer_size ADPCM缓冲区大小
 * @param encoded_bytes 实际编码的字节数
 * @return 错误码
 */
ima_adpcm_error_t ima_adpcm_encode(ima_adpcm_encoder_state_t *encoder,
                                  const int16_t *pcm_data,
                                  size_t pcm_samples,
                                  uint8_t *adpcm_data,
                                  size_t adpcm_buffer_size,
                                  size_t *encoded_bytes);

/**
 * IMA ADPCM批量解码
 * 
 * @param decoder 解码器状态
 * @param adpcm_data ADPCM输入数据
 * @param adpcm_bytes ADPCM数据字节数
 * @param pcm_data 16位PCM输出缓冲区
 * @param pcm_buffer_samples PCM缓冲区样本数
 * @param decoded_samples 实际解码的样本数
 * @return 错误码
 */
ima_adpcm_error_t ima_adpcm_decode(ima_adpcm_decoder_state_t *decoder,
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
ima_adpcm_error_t ima_adpcm_encoder_reset(ima_adpcm_encoder_state_t *encoder);

/**
 * 重置解码器状态
 * 
 * @param decoder 解码器状态
 * @return 错误码
 */
ima_adpcm_error_t ima_adpcm_decoder_reset(ima_adpcm_decoder_state_t *decoder);

/**
 * 获取压缩比信息
 * 
 * @param pcm_samples PCM样本数
 * @return 压缩后的字节数
 */
size_t ima_adpcm_get_compressed_size(size_t pcm_samples);

/**
 * 获取解压缩后的样本数
 * 
 * @param adpcm_bytes ADPCM字节数
 * @return PCM样本数
 */
size_t ima_adpcm_get_decompressed_samples(size_t adpcm_bytes);

#ifdef __cplusplus
}
#endif

#endif /* IMA_ADPCM_CODEC_H */