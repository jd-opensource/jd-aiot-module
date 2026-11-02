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

/** 录音测试服务状态，对应0x8FEE固定8字节载荷。 */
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

/**
 * @brief 返回录音测试服务描述，供app_main注册。
 *
 * @return 录音测试服务描述指针。
 */
const app_service_t *audio_record_service(void);

/**
 * @brief 查询录音测试是否已离开正常业务态。
 *
 * @return true表示录音测试模式处于活动状态，false表示处于正常业务态。
 */
bool audio_record_mode_active(void);

/**
 * @brief 异步启停录音测试HTTP服务，结果通过回调返回。
 *
 * @param mode 录音测试服务的启停模式值。
 * @param cb 启停操作完成后的非空状态回调。
 * @param ctx 透传给状态回调的调用者上下文。
 * @return true表示结果已同步返回或将异步返回，false表示回调为空且未执行操作。
 */
bool audio_record_set_enabled_async(uint8_t mode, audio_test_status_cb_t cb, void *ctx);

/**
 * @brief 立即进入测试互斥态，并在下一次网络就绪后启动HTTP服务。
 *
 * 本接口只回调一次最终状态；等待网络期间不会先返回NO_NETWORK。
 *
 * @param cb 接收最终启服状态的非空回调。
 * @param ctx 透传给状态回调的调用者上下文。
 * @return true表示请求已进入控制队列，false表示请求已被同步拒绝。
 */
bool audio_record_enable_after_network_async(audio_test_status_cb_t cb, void *ctx);

#ifdef __cplusplus
}
#endif
