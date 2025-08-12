/**
 * @file ima_adpcm_codec.c
 * @brief IMA ADPCM编解码器实现
 */

#include "ima_adpcm_codec.h"
#include <string.h>

/**
 * IMA ADPCM步长表
 * 用于根据步长索引获取量化步长
 */
static const int16_t ima_step_table[89] = {
    7, 8, 9, 10, 11, 12, 13, 14,
    16, 17, 19, 21, 23, 25, 28, 31,
    34, 37, 41, 45, 50, 55, 60, 66,
    73, 80, 88, 97, 107, 118, 130, 143,
    157, 173, 190, 209, 230, 253, 279, 307,
    337, 371, 408, 449, 494, 544, 598, 658,
    724, 796, 876, 963, 1060, 1166, 1282, 1411,
    1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024,
    3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484,
    7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
    15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794,
    32767
};

/**
 * IMA ADPCM索引表
 * 用于根据编码值调整步长索引
 */
static const int8_t ima_index_table[16] = {
    -1, -1, -1, -1, 2, 4, 6, 8,
    -1, -1, -1, -1, 2, 4, 6, 8
};

/**
 * 初始化编码器
 */
ima_adpcm_error_t ima_adpcm_encoder_init(ima_adpcm_encoder_state_t *encoder) {
    if (!encoder) {
        return IMA_ADPCM_ERROR_NULL_POINTER;
    }

    encoder->prev_sample = 0;
    encoder->step_index = 0;
    return IMA_ADPCM_SUCCESS;
}

/**
 * 初始化解码器
 */
ima_adpcm_error_t ima_adpcm_decoder_init(ima_adpcm_decoder_state_t *decoder) {
    if (!decoder) {
        return IMA_ADPCM_ERROR_NULL_POINTER;
    }

    decoder->prev_sample = 0;
    decoder->step_index = 0;
    return IMA_ADPCM_SUCCESS;
}

/**
 * 编码单个样本
 * 
 * 算法步骤:
 * 1. 计算与前一个样本的差值
 * 2. 根据当前步长对差值进行量化
 * 3. 更新步长索引
 * 4. 更新前一个样本值
 */
uint8_t ima_adpcm_encode_sample(ima_adpcm_encoder_state_t *encoder, int16_t pcm_sample) {
    int32_t diff = pcm_sample - encoder->prev_sample;
    uint8_t code = 0;
    int16_t step = ima_step_table[encoder->step_index];
    
    // 计算4位ADPCM码
    if (diff < 0) {
        code = 8;
        diff = -diff;
    }
    
    if (diff >= step * 4) {
        code |= 7;
        diff = step * 4;
    } else {
        if (diff >= step * 2) {
            code |= 2;
            diff -= step * 2;
        }
        if (diff >= step) {
            code |= 1;
            diff -= step;
        }
        code |= (diff * 2 >= step) ? 4 : 0;
    }

    // 根据编码更新预测值
    diff = 0;
    if (code & 4) diff += step;
    if (code & 2) diff += step >> 1;
    if (code & 1) diff += step >> 2;
    diff += step >> 3;
    
    if (code & 8) {
        encoder->prev_sample -= diff;
        if (encoder->prev_sample < -32768) {
            encoder->prev_sample = -32768;
        }
    } else {
        encoder->prev_sample += diff;
        if (encoder->prev_sample > 32767) {
            encoder->prev_sample = 32767;
        }
    }

    // 更新步长索引
    encoder->step_index += ima_index_table[code & 0x7];
    if (encoder->step_index < 0) {
        encoder->step_index = 0;
    } else if (encoder->step_index > 88) {
        encoder->step_index = 88;
    }

    return code & 0x0f;
}

/**
 * 解码单个样本
 * 
 * 算法步骤:
 * 1. 根据ADPCM码和当前步长计算差值
 * 2. 更新预测值
 * 3. 更新步长索引
 */
int16_t ima_adpcm_decode_sample(ima_adpcm_decoder_state_t *decoder, uint8_t adpcm_sample) {
    int16_t step = ima_step_table[decoder->step_index];
    int32_t diff = step >> 3;

    if (adpcm_sample & 4) diff += step;
    if (adpcm_sample & 2) diff += step >> 1;
    if (adpcm_sample & 1) diff += step >> 2;

    if (adpcm_sample & 8) {
        decoder->prev_sample -= diff;
        if (decoder->prev_sample < -32768) {
            decoder->prev_sample = -32768;
        }
    } else {
        decoder->prev_sample += diff;
        if (decoder->prev_sample > 32767) {
            decoder->prev_sample = 32767;
        }
    }

    decoder->step_index += ima_index_table[adpcm_sample & 0x7];
    if (decoder->step_index < 0) {
        decoder->step_index = 0;
    } else if (decoder->step_index > 88) {
        decoder->step_index = 88;
    }

    return decoder->prev_sample;
}

/**
 * 批量编码
 */
ima_adpcm_error_t ima_adpcm_encode(ima_adpcm_encoder_state_t *encoder,
                                  const int16_t *pcm_data,
                                  size_t pcm_samples,
                                  uint8_t *adpcm_data,
                                  size_t adpcm_buffer_size,
                                  size_t *encoded_bytes) {
    if (!encoder || !pcm_data || !adpcm_data || !encoded_bytes) {
        return IMA_ADPCM_ERROR_NULL_POINTER;
    }

    // 检查缓冲区大小
    size_t required_size = (pcm_samples + 1) / 2;  // 每个字节存储2个样本
    if (adpcm_buffer_size < required_size) {
        return IMA_ADPCM_ERROR_BUFFER_TOO_SMALL;
    }

    size_t i;
    *encoded_bytes = 0;
    uint8_t byte = 0;

    for (i = 0; i < pcm_samples; i++) {
        uint8_t code = ima_adpcm_encode_sample(encoder, pcm_data[i]);
        
        if (i & 1) {
            // 奇数样本,写入低4位
            byte |= code;
            adpcm_data[*encoded_bytes] = byte;
            (*encoded_bytes)++;
        } else {
            // 偶数样本,写入高4位
            byte = code << 4;
        }
    }

    // 处理最后一个不完整字节
    if (pcm_samples & 1) {
        adpcm_data[*encoded_bytes] = byte;
        (*encoded_bytes)++;
    }

    return IMA_ADPCM_SUCCESS;
}

/**
 * 批量解码
 */
ima_adpcm_error_t ima_adpcm_decode(ima_adpcm_decoder_state_t *decoder,
                                  const uint8_t *adpcm_data,
                                  size_t adpcm_bytes,
                                  int16_t *pcm_data,
                                  size_t pcm_buffer_samples,
                                  size_t *decoded_samples) {
    if (!decoder || !adpcm_data || !pcm_data || !decoded_samples) {
        return IMA_ADPCM_ERROR_NULL_POINTER;
    }

    // 检查缓冲区大小
    size_t max_samples = adpcm_bytes * 2;  // 每个字节包含2个样本
    if (pcm_buffer_samples < max_samples) {
        return IMA_ADPCM_ERROR_BUFFER_TOO_SMALL;
    }

    size_t i;
    *decoded_samples = 0;

    for (i = 0; i < adpcm_bytes; i++) {
        // 解码高4位
        pcm_data[*decoded_samples] = ima_adpcm_decode_sample(decoder, (adpcm_data[i] >> 4) & 0x0f);
        (*decoded_samples)++;

        // 解码低4位
        if (*decoded_samples < pcm_buffer_samples) {
            pcm_data[*decoded_samples] = ima_adpcm_decode_sample(decoder, adpcm_data[i] & 0x0f);
            (*decoded_samples)++;
        }
    }

    return IMA_ADPCM_SUCCESS;
}

/**
 * 重置编码器状态
 */
ima_adpcm_error_t ima_adpcm_encoder_reset(ima_adpcm_encoder_state_t *encoder) {
    return ima_adpcm_encoder_init(encoder);
}

/**
 * 重置解码器状态
 */
ima_adpcm_error_t ima_adpcm_decoder_reset(ima_adpcm_decoder_state_t *decoder) {
    return ima_adpcm_decoder_init(decoder);
}

/**
 * 获取压缩后的大小
 */
size_t ima_adpcm_get_compressed_size(size_t pcm_samples) {
    return (pcm_samples + 1) / 2;  // 每个字节存储2个样本,向上取整
}

/**
 * 获取解压缩后的样本数
 */
size_t ima_adpcm_get_decompressed_samples(size_t adpcm_bytes) {
    return adpcm_bytes * 2;  // 每个字节解码为2个样本
}