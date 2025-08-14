#ifndef AUDIO_FILE_HANDLER_H
#define AUDIO_FILE_HANDLER_H

#include <stdint.h>
#include <stdlib.h>
#include "esp_err.h"

// 音频消息结构
typedef struct {
    char mid[37];          // 消息唯一标识符 (UUID_STRING_LEN+1)
    char *buffer;          // Base64编码的音频数据
    int buffer_size;
    int buffer_len;
    int index;            // 音频片段序号
} audio_message_t;

/**
 * @brief 创建音频消息结构
 * @param audio_max_len 最大音频长度
 * @return 成功返回音频消息结构指针，失败返回NULL
 */
audio_message_t* audio_message_create(int audio_max_len);

/**
 * @brief 发送音频消息
 * @param msg 音频消息结构指针
 * @param audio_data 音频数据
 * @param data_len 数据长度
 * @return 成功返回0，失败返回-1
 */
int audio_message_send(audio_message_t *msg, const uint8_t *audio_data, size_t data_len);

/**
 * @brief 读取并发送音频文件
 * @param filename 音频文件路径
 * @return 成功返回0，失败返回-1
 */
int read_and_send_audio_file(const char *filename);

int audio_finish_event_send(audio_message_t *am);

void audio_message_set(void);
audio_message_t *audio_message_get(void);

#endif // AUDIO_FILE_HANDLER_H