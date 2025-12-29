#ifndef TRANSMISSION_TIMING_H
#define TRANSMISSION_TIMING_H

#include <stdint.h>
#include <stdbool.h>
#include <pthread.h>


#define VOICE_TRANSMISSION_TIMING_FLAG      0


#ifdef __cplusplus
extern "C" {
#endif

// 状态定义
typedef enum {
    TIMING_STATE_IDLE = 0,                    // 空闲状态
    TIMING_STATE_WAITING_STOP_RESPONSE,      // 等待stop-transmission响应
    TIMING_STATE_WAITING_SET_PROP,           // 等待set-properties
    TIMING_STATE_COMPLETED                   // 完成状态
} timing_state_t;

// 单次测量记录
typedef struct {
    uint64_t transmission_end_time;           // 语音传输结束时间戳（毫秒）
    uint64_t stop_response_time;              // stop-transmission响应接收时间戳（毫秒）
    uint64_t set_properties_time;             // set-properties接收时间戳（毫秒）
    uint32_t end_to_response_interval_ms;     // 传输结束到响应的间隔时间（毫秒）
    uint32_t response_to_setprop_interval_ms; // 响应到set-properties的间隔时间（毫秒）
    uint32_t total_interval_ms;               // 总间隔时间（毫秒）
    bool is_success;                          // 是否成功配对
} timing_record_t;

// 统计信息
typedef struct {
    uint32_t total_attempts;                  // 总尝试次数
    uint32_t success_count;                   // 成功次数
    uint32_t failure_count;                   // 失败次数
    
    // 第一段间隔统计（传输结束到stop响应）
    uint32_t min_end_to_response_ms;          // 最小第一段间隔时间
    uint32_t max_end_to_response_ms;          // 最大第一段间隔时间
    uint64_t total_end_to_response_ms;        // 总第一段间隔时间
    uint32_t avg_end_to_response_ms;          // 平均第一段间隔时间
    
    // 第二段间隔统计（stop响应到set-properties）
    uint32_t min_response_to_setprop_ms;      // 最小第二段间隔时间
    uint32_t max_response_to_setprop_ms;      // 最大第二段间隔时间
    uint64_t total_response_to_setprop_ms;    // 总第二段间隔时间
    uint32_t avg_response_to_setprop_ms;      // 平均第二段间隔时间
    
    // 总间隔统计（传输结束到set-properties）
    uint32_t min_total_interval_ms;           // 最小总间隔时间
    uint32_t max_total_interval_ms;           // 最大总间隔时间
    uint64_t total_interval_sum_ms;           // 总间隔时间累计
    uint32_t avg_total_interval_ms;           // 平均总间隔时间
    
    timing_record_t last_record;              // 最后一次记录
} timing_statistics_t;

// 主要的时间测量管理结构
typedef struct {
    timing_state_t state;                     // 当前状态
    timing_statistics_t stats;                // 统计信息
    pthread_mutex_t mutex;                    // 线程安全锁
    bool initialized;                         // 是否已初始化
    uint64_t last_transmission_end_time;      // 上次传输结束时间
    uint64_t last_stop_response_time;         // 上次stop响应时间
} transmission_timing_t;

// 接口函数
/**
 * @brief 初始化时间测量模块
 * @return 0 成功，-1 失败
 */
int transmission_timing_init(void);

/**
 * @brief 反初始化时间测量模块
 */
void transmission_timing_deinit(void);

/**
 * @brief 记录语音传输结束时间（时间点1）
 * @return 0 成功，-1 失败
 */
int transmission_timing_record_transmission_end(void);

/**
 * @brief 记录stop-transmission响应接收时间（时间点2）
 * @return 0 成功，-1 失败
 */
int transmission_timing_record_stop_response(void);

/**
 * @brief 记录set-properties接收时间并计算间隔（时间点3）
 * @return 0 成功，-1 失败
 */
int transmission_timing_record_set_properties(void);

/**
 * @brief 兼容性函数：记录stop-transmission发送时间（保持向后兼容）
 * @deprecated 请使用 transmission_timing_record_transmission_end
 * @return 0 成功，-1 失败
 */
int transmission_timing_record_stop_transmission(void);

/**
 * @brief 获取当前统计信息
 * @param stats 输出统计信息
 * @return 0 成功，-1 失败
 */
int transmission_timing_get_statistics(timing_statistics_t *stats);

/**
 * @brief 打印统计信息
 */
void transmission_timing_print_statistics(void);

/**
 * @brief 重置统计信息
 */
void transmission_timing_reset_statistics(void);

/**
 * @brief 获取当前时间戳（毫秒）
 * @return 时间戳
 */
uint64_t transmission_timing_get_timestamp_ms(void);

#ifdef __cplusplus
}
#endif

#endif // TRANSMISSION_TIMING_H