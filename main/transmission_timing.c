#include "transmission_timing.h"
#include "hal_log.h"
#include <sys/time.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

// 全局时间测量实例
static transmission_timing_t g_timing = {0};

uint64_t transmission_timing_get_timestamp_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)(tv.tv_sec) * 1000 + (uint64_t)(tv.tv_usec) / 1000;
}

int transmission_timing_init(void)
{
    if (g_timing.initialized) {
        hal_log_warn("Transmission timing already initialized");
        return 0;
    }

    memset(&g_timing, 0, sizeof(transmission_timing_t));
    
    // 初始化互斥锁
    if (pthread_mutex_init(&g_timing.mutex, NULL) != 0) {
        hal_log_err("Failed to initialize mutex");
        return -1;
    }

    // 初始化统计信息
    g_timing.stats.min_end_to_response_ms = UINT32_MAX;
    g_timing.stats.max_end_to_response_ms = 0;
    g_timing.stats.min_response_to_setprop_ms = UINT32_MAX;
    g_timing.stats.max_response_to_setprop_ms = 0;
    g_timing.stats.min_total_interval_ms = UINT32_MAX;
    g_timing.stats.max_total_interval_ms = 0;
    g_timing.state = TIMING_STATE_IDLE;
    g_timing.initialized = true;

    hal_log_info("Transmission timing module initialized");
    return 0;
}

void transmission_timing_deinit(void)
{
    if (!g_timing.initialized) {
        return;
    }

    pthread_mutex_destroy(&g_timing.mutex);
    memset(&g_timing, 0, sizeof(transmission_timing_t));
    
    hal_log_info("Transmission timing module deinitialized");
}

int transmission_timing_record_transmission_end(void)
{
    if (!g_timing.initialized) {
        hal_log_err("Timing module not initialized");
        return -1;
    }

    pthread_mutex_lock(&g_timing.mutex);

    uint64_t current_time = transmission_timing_get_timestamp_ms();
    
    // 检查状态机
    if (g_timing.state == TIMING_STATE_WAITING_STOP_RESPONSE ||
        g_timing.state == TIMING_STATE_WAITING_SET_PROP) {
        // 上一次测量还没有完成，记录为失败
        g_timing.stats.failure_count++;
        g_timing.stats.total_attempts++;
        
        hal_log_warn("Previous transmission timing incomplete, failure count: %u",
                    g_timing.stats.failure_count);
        
        // 记录失败的记录
        g_timing.stats.last_record.transmission_end_time = g_timing.last_transmission_end_time;
        g_timing.stats.last_record.stop_response_time = 0;
        g_timing.stats.last_record.set_properties_time = 0;
        g_timing.stats.last_record.end_to_response_interval_ms = 0;
        g_timing.stats.last_record.response_to_setprop_interval_ms = 0;
        g_timing.stats.last_record.total_interval_ms = 0;
        g_timing.stats.last_record.is_success = false;
    }

    // 记录新的传输结束时间
    g_timing.last_transmission_end_time = current_time;
    g_timing.state = TIMING_STATE_WAITING_STOP_RESPONSE;

    pthread_mutex_unlock(&g_timing.mutex);

    hal_log_info("Transmission end recorded at %llu ms", current_time);
    return 0;
}

int transmission_timing_record_stop_response(void)
{
    if (!g_timing.initialized) {
        hal_log_err("Timing module not initialized");
        return -1;
    }

    pthread_mutex_lock(&g_timing.mutex);

    uint64_t current_time = transmission_timing_get_timestamp_ms();
    
    // 检查状态机
    if (g_timing.state != TIMING_STATE_WAITING_STOP_RESPONSE) {
        hal_log_warn("Received stop-response without corresponding transmission end");
        pthread_mutex_unlock(&g_timing.mutex);
        return -1;
    }

    // 记录stop响应时间并转换状态
    g_timing.last_stop_response_time = current_time;
    g_timing.state = TIMING_STATE_WAITING_SET_PROP;

    uint32_t interval_ms = (uint32_t)(current_time - g_timing.last_transmission_end_time);
    
    pthread_mutex_unlock(&g_timing.mutex);

    hal_log_info("Stop-response recorded at %llu ms, end-to-response interval: %u ms",
                current_time, interval_ms);
    return 0;
}

int transmission_timing_record_stop_transmission(void)
{
    // 兼容性函数：将stop-transmission发送时间作为传输结束时间记录
    hal_log_warn("Using deprecated function transmission_timing_record_stop_transmission, please use transmission_timing_record_transmission_end");
    return transmission_timing_record_transmission_end();
}

int transmission_timing_record_set_properties(void)
{
    if (!g_timing.initialized) {
        hal_log_err("Timing module not initialized");
        return -1;
    }

    pthread_mutex_lock(&g_timing.mutex);

    uint64_t current_time = transmission_timing_get_timestamp_ms();
    
    // 检查状态机
    if (g_timing.state != TIMING_STATE_WAITING_SET_PROP) {
        hal_log_warn("Received set-properties without corresponding stop-response");
        pthread_mutex_unlock(&g_timing.mutex);
        return -1;
    }

    // 计算两个间隔时间
    uint32_t end_to_response_ms = (uint32_t)(g_timing.last_stop_response_time - g_timing.last_transmission_end_time);
    uint32_t response_to_setprop_ms = (uint32_t)(current_time - g_timing.last_stop_response_time);
    uint32_t total_interval_ms = (uint32_t)(current_time - g_timing.last_transmission_end_time);
    
    // 更新统计信息
    g_timing.stats.success_count++;
    g_timing.stats.total_attempts++;
    
    // 更新第一段间隔统计（传输结束到stop响应）
    g_timing.stats.total_end_to_response_ms += end_to_response_ms;
    g_timing.stats.avg_end_to_response_ms = (uint32_t)(g_timing.stats.total_end_to_response_ms / g_timing.stats.success_count);
    if (end_to_response_ms < g_timing.stats.min_end_to_response_ms) {
        g_timing.stats.min_end_to_response_ms = end_to_response_ms;
    }
    if (end_to_response_ms > g_timing.stats.max_end_to_response_ms) {
        g_timing.stats.max_end_to_response_ms = end_to_response_ms;
    }
    
    // 更新第二段间隔统计（stop响应到set-properties）
    g_timing.stats.total_response_to_setprop_ms += response_to_setprop_ms;
    g_timing.stats.avg_response_to_setprop_ms = (uint32_t)(g_timing.stats.total_response_to_setprop_ms / g_timing.stats.success_count);
    if (response_to_setprop_ms < g_timing.stats.min_response_to_setprop_ms) {
        g_timing.stats.min_response_to_setprop_ms = response_to_setprop_ms;
    }
    if (response_to_setprop_ms > g_timing.stats.max_response_to_setprop_ms) {
        g_timing.stats.max_response_to_setprop_ms = response_to_setprop_ms;
    }
    
    // 更新总间隔统计（传输结束到set-properties）
    g_timing.stats.total_interval_sum_ms += total_interval_ms;
    g_timing.stats.avg_total_interval_ms = (uint32_t)(g_timing.stats.total_interval_sum_ms / g_timing.stats.success_count);
    if (total_interval_ms < g_timing.stats.min_total_interval_ms) {
        g_timing.stats.min_total_interval_ms = total_interval_ms;
    }
    if (total_interval_ms > g_timing.stats.max_total_interval_ms) {
        g_timing.stats.max_total_interval_ms = total_interval_ms;
    }

    // 记录最后一次成功的记录
    g_timing.stats.last_record.transmission_end_time = g_timing.last_transmission_end_time;
    g_timing.stats.last_record.stop_response_time = g_timing.last_stop_response_time;
    g_timing.stats.last_record.set_properties_time = current_time;
    g_timing.stats.last_record.end_to_response_interval_ms = end_to_response_ms;
    g_timing.stats.last_record.response_to_setprop_interval_ms = response_to_setprop_ms;
    g_timing.stats.last_record.total_interval_ms = total_interval_ms;
    g_timing.stats.last_record.is_success = true;

    // 状态转换
    g_timing.state = TIMING_STATE_COMPLETED;

    pthread_mutex_unlock(&g_timing.mutex);

    hal_log_info("Set-properties recorded at %llu ms", current_time);
    hal_log_info("End-to-response: %u ms, Response-to-setprop: %u ms, Total: %u ms",
                end_to_response_ms, response_to_setprop_ms, total_interval_ms);
    return 0;
}

int transmission_timing_get_statistics(timing_statistics_t *stats)
{
    if (!g_timing.initialized || !stats) {
        hal_log_err("Invalid parameters");
        return -1;
    }

    pthread_mutex_lock(&g_timing.mutex);
    memcpy(stats, &g_timing.stats, sizeof(timing_statistics_t));
    pthread_mutex_unlock(&g_timing.mutex);

    return 0;
}

void transmission_timing_print_statistics(void)
{
    if (!g_timing.initialized) {
        hal_log_err("Timing module not initialized");
        return;
    }

    pthread_mutex_lock(&g_timing.mutex);

    hal_log_info("=== Transmission Timing Statistics (3-Point Chain) ===");
    hal_log_info("Total attempts: %u", g_timing.stats.total_attempts);
    hal_log_info("Success count: %u", g_timing.stats.success_count);
    hal_log_info("Failure count: %u", g_timing.stats.failure_count);
    
    if (g_timing.stats.success_count > 0) {
        hal_log_info("Success rate: %.2f%%",
                    (float)g_timing.stats.success_count * 100.0f / g_timing.stats.total_attempts);
        
        hal_log_info("--- End-to-Response Interval (Point 1 -> Point 2) ---");
        hal_log_info("Average: %u ms", g_timing.stats.avg_end_to_response_ms);
        hal_log_info("Min: %u ms", g_timing.stats.min_end_to_response_ms);
        hal_log_info("Max: %u ms", g_timing.stats.max_end_to_response_ms);
        
        hal_log_info("--- Response-to-SetProp Interval (Point 2 -> Point 3) ---");
        hal_log_info("Average: %u ms", g_timing.stats.avg_response_to_setprop_ms);
        hal_log_info("Min: %u ms", g_timing.stats.min_response_to_setprop_ms);
        hal_log_info("Max: %u ms", g_timing.stats.max_response_to_setprop_ms);
        
        hal_log_info("--- Total Interval (Point 1 -> Point 3) ---");
        hal_log_info("Average: %u ms", g_timing.stats.avg_total_interval_ms);
        hal_log_info("Min: %u ms", g_timing.stats.min_total_interval_ms);
        hal_log_info("Max: %u ms", g_timing.stats.max_total_interval_ms);
        
        if (g_timing.stats.last_record.is_success) {
            hal_log_info("--- Last Successful Measurement ---");
            hal_log_info("End-to-Response: %u ms", g_timing.stats.last_record.end_to_response_interval_ms);
            hal_log_info("Response-to-SetProp: %u ms", g_timing.stats.last_record.response_to_setprop_interval_ms);
            hal_log_info("Total: %u ms", g_timing.stats.last_record.total_interval_ms);
        }
    } else {
        hal_log_info("No successful measurements yet");
    }
    
    const char* state_str = "UNKNOWN";
    switch (g_timing.state) {
        case TIMING_STATE_IDLE: state_str = "IDLE"; break;
        case TIMING_STATE_WAITING_STOP_RESPONSE: state_str = "WAITING_STOP_RESPONSE"; break;
        case TIMING_STATE_WAITING_SET_PROP: state_str = "WAITING_SET_PROP"; break;
        case TIMING_STATE_COMPLETED: state_str = "COMPLETED"; break;
    }
    hal_log_info("Current state: %s", state_str);
    hal_log_info("========================================================");

    pthread_mutex_unlock(&g_timing.mutex);
}

void transmission_timing_reset_statistics(void)
{
    if (!g_timing.initialized) {
        hal_log_err("Timing module not initialized");
        return;
    }

    pthread_mutex_lock(&g_timing.mutex);

    // 重置统计信息，但保持初始化状态和互斥锁
    memset(&g_timing.stats, 0, sizeof(timing_statistics_t));
    g_timing.stats.min_end_to_response_ms = UINT32_MAX;
    g_timing.stats.max_end_to_response_ms = 0;
    g_timing.stats.min_response_to_setprop_ms = UINT32_MAX;
    g_timing.stats.max_response_to_setprop_ms = 0;
    g_timing.stats.min_total_interval_ms = UINT32_MAX;
    g_timing.stats.max_total_interval_ms = 0;
    g_timing.state = TIMING_STATE_IDLE;
    g_timing.last_transmission_end_time = 0;
    g_timing.last_stop_response_time = 0;

    pthread_mutex_unlock(&g_timing.mutex);

    hal_log_info("Transmission timing statistics reset (3-point chain)");
}