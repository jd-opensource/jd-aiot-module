#ifndef AUDIO_FILE_HANDLER_H
#define AUDIO_FILE_HANDLER_H

#include <stdint.h>
#include <stdlib.h>
#include <esp_system.h>

#ifdef __cplusplus
extern "C" {
#endif

// 常量定义
#define CMD_MAX_LEN 256
#define MAX_FRAME_SIZE (800)  // 800 per frame

// 音频消息结构体
typedef struct {
    char mid[37];           // 消息ID (UUID格式: 36字符 + '\0')
    uint32_t index;        // 消息序号
    uint8_t *buffer;       // 消息缓冲区
    size_t buffer_size;    // 缓冲区大小
    size_t buffer_len;     // 当前缓冲区使用长度
} audio_message_t;

// 函数声明
int uuid_generate(char uuid[37]);  // UUID生成函数声明

// 创建音频消息对象
audio_message_t* audio_message_create(int audio_max_len);

// 发送音频消息
int audio_message_send(audio_message_t *msg, const uint8_t *audio_data, size_t data_len);

// 音频消息JSON格式化宏
#if 0
#define AUDIO_SEND_JSON_STRING_HEAD(buf, mid, index) \
    snprintf((char *)buf, CMD_MAX_LEN, \
             "{\"mid\":\"%s\",\"index\":%ld,\"data\":\"", \
             mid, index)

#define AUDIO_SEND_JSON_STRING_END(buf, size) \
    snprintf((char *)buf, size, "\"}")
#endif

#ifdef __cplusplus
}
#endif

#endif /* AUDIO_FILE_HANDLER_H */