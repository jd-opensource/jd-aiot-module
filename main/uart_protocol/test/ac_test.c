#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_system.h"
#include "esp_log.h"
#include "hal_log.h"
#include "uart_handler.h"
#include "ac_controller_test.h"

// 测试任务
void ac_test_task(void *pvParameters) {
    hal_log_info("空调控制器测试任务开始");
    
    // 等待系统初始化完成
    vTaskDelay(1000 / portTICK_PERIOD_MS);
    
    // 运行所有测试
    ac_test_run_all_tests();
    
    hal_log_info("空调控制器测试任务完成");
    
    // 测试完成后删除任务
    vTaskDelete(NULL);
}

// 启动空调控制器测试
void start_ac_controller_test(void) {
    hal_log_info("启动空调控制器测试...");
    
    // 初始化UART（如果需要）
    // uart_recive_handler();
    
    // 创建测试任务
    xTaskCreate(ac_test_task, "ac_test_task", 8192, NULL, 5, NULL);
}

// 独立测试主函数（可选，如果需要独立运行测试）
void app_main_test(void) {
    hal_log_info("=== ESP32C3 空调控制器测试程序 ===");
    
    // 初始化系统
    // 注意：这里可能需要根据实际项目的初始化流程进行调整
    
    // 启动测试
    start_ac_controller_test();
    
    // 保持主任务运行
    while (1) {
        vTaskDelay(10000 / portTICK_PERIOD_MS);
    }
}