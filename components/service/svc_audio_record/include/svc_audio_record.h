/* 本地声学测试的 AT 接口：开关录音上传和 WAV 播放。 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "app_service.h"

#ifdef __cplusplus
extern "C"
{
#endif

/** 录音测试服务操作结果，写入0x8FEE响应首字节。 */
typedef enum
{
    AUDIO_TEST_RESULT_OK = 0,           /*!< 操作成功 */
    AUDIO_TEST_RESULT_BAD_ARG = 1,      /*!< 开关值或参数格式无效 */
    AUDIO_TEST_RESULT_BUSY = 2,         /*!< 控制队列繁忙，命令未受理 */
    AUDIO_TEST_RESULT_NO_NETWORK = 3,   /*!< 尚未取得可用IP地址 */
    AUDIO_TEST_RESULT_START_FAIL = 4,   /*!< HTTP服务启动失败 */
    AUDIO_TEST_RESULT_CLEANUP_FAIL = 5, /*!< 模式退出或HTTP服务停止失败 */
} audio_test_result_t;

/** 录音测试服务状态，对应0x8FEE固定8字节载荷；除结果码外均为当前状态快照。 */
typedef struct
{
    audio_test_result_t result;         /*!< 本次控制命令结果 */
    bool enabled;                       /*!< HTTP/WebSocket服务是否仍启用 */
    uint32_t ipv4;                      /*!< 服务IPv4地址，按网络字节序保存 */
    uint16_t port;                      /*!< 服务监听端口，响应中按大端序发送 */
} audio_test_server_status_t;

/**
 * @brief 异步启停完成回调。
 *
 * 正常排队后在audio_ctrl执行，参数错误或队列满时可能在调用者上下文同步执行。
 *
 * @param status 本次控制命令的服务状态。
 * @param ctx 调用者传入的回调上下文。
 * @return 无返回值。
 */
typedef void (*audio_test_status_cb_t)(const audio_test_server_status_t *status, void *ctx);

const app_service_t *audio_record_service(void);

bool audio_record_mode_active(void);

void audio_record_get_status(audio_test_result_t result, audio_test_server_status_t *status);

bool audio_record_enable_after_network_async(audio_test_status_cb_t cb, void *ctx);

#ifdef __cplusplus
}
#endif
