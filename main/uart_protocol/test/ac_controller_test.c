#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal_log.h"
#include "ac_controller_test.h"
#include "uart_handler.h"

static test_result_t test_results = {0};
ac_status_t test_status = {0};

#define AC_TEST_ASSERT(condition, message) \
    do { \
        test_results.total_tests++; \
        if (condition) { \
            test_results.passed_tests++; \
            hal_log_info("[PASS] %s", message); \
        } else { \
            test_results.failed_tests++; \
            hal_log_err("[FAIL] %s", message); \
        } \
    } while(0)

// 测试初始化
void ac_test_init(void) {
    memset(&test_results, 0, sizeof(test_result_t));
    ac_protocol_init();
    hal_log_info("=== 空调控制器测试开始 ===");
}

// 运行所有测试
void ac_test_run_all_tests(void) {
    ac_test_init();
    
    hal_log_info("开始测试布尔类型setter函数...");
    ac_test_boolean_setters();
    
    hal_log_info("开始测试数值类型setter函数...");
    ac_test_numeric_setters();
    
    hal_log_info("开始测试定时功能...");
    ac_test_timer_functions();
    
    hal_log_info("开始测试温度补偿功能...");
    ac_test_temp_compensation();
    
    ac_query_status();
    ac_send_protocol();
    ac_control_buzzer(BUZZER_SOUND_ONCE);
    ac_send_status_response();
    ac_get_led_response();
    
    ac_test_show_results();
}

// 测试布尔类型setter函数
void ac_test_boolean_setters(void) {
    // ac_status_t test_results;

    hal_log_info("--- 测试布尔类型setter函数 ---");
    
    // 测试电源开关
    ac_set_command_status(AC_CMD_POWER, true);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.power == true, "设置电源开启");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);
    
    ac_set_command_status(AC_CMD_POWER, false);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.power == false, "设置电源关闭");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);
    
    // 测试上下扫风
    ac_set_command_status(AC_CMD_SWING_VERTICAL, true);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.swing_vertical == true, "设置上下扫风开启");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);
    
    ac_set_command_status(AC_CMD_SWING_VERTICAL, false);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.swing_vertical == false, "设置上下扫风关闭");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);
    
    // 测试左右扫风
    ac_set_command_status(AC_CMD_SWING_HORIZONTAL, true);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.swing_horizontal == true, "设置左右扫风开启");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);
    
    ac_set_command_status(AC_CMD_SWING_HORIZONTAL, false);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.swing_horizontal == false, "设置左右扫风关闭");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);
    
    // 测试ECO模式
    ac_set_command_status(AC_CMD_ECO_MODE, true);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.eco_mode == true, "设置ECO模式开启");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);
    
    ac_set_command_status(AC_CMD_ECO_MODE, false);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.eco_mode == false, "设置ECO模式关闭");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    // 测试显示功能
    ac_set_command_status(AC_CMD_DISPLAY, true);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.display == true, "设置显示功能开启");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    ac_set_command_status(AC_CMD_DISPLAY, false);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.display == false, "设置显示功能关闭");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    // 测试健康模式
    ac_set_command_status(AC_CMD_HEALTH_MODE, true);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.health_mode == true, "设置健康模式开启");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    ac_set_command_status(AC_CMD_HEALTH_MODE, false);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.health_mode == false, "设置健康模式关闭");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    // 测试强力模式
    ac_set_command_status(AC_CMD_STRONG_MODE, true);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.strong_mode == true, "设置强力模式开启");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    ac_set_command_status(AC_CMD_STRONG_MODE, false);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.strong_mode == false, "设置强力模式关闭");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    // 测试人感功能
    ac_set_command_status(AC_CMD_HUMAN_SENSING, true);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.human_sensing == true, "设置人感功能开启");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    ac_set_command_status(AC_CMD_HUMAN_SENSING, false);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.human_sensing == false, "设置人感功能关闭");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    // 测试自清洁模式
    ac_set_command_status(AC_CMD_SELF_CLEANING, true);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.self_cleaning == true, "设置自清洁模式开启");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    ac_set_command_status(AC_CMD_SELF_CLEANING, false);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.self_cleaning == false, "设置自清洁模式关闭");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    // 测试电辅热功能
    ac_set_command_status(AC_CMD_AUXILIARY_HEAT, true);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.auxiliary_heat == true, "设置电辅热功能开启");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    ac_set_command_status(AC_CMD_AUXILIARY_HEAT, false);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.auxiliary_heat == false, "设置电辅热功能关闭");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    hal_log_info("布尔类型setter函数测试完成");
}

// 测试数值类型setter函数
void ac_test_numeric_setters(void) {
    // ac_status_t test_results;
    
    hal_log_info("--- 测试数值类型setter函数 ---");
    
    // 测试模式设置
    ac_set_mode(AC_MODE_AUTO);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.mode == AC_MODE_AUTO, "设置自动模式");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    ac_set_mode(AC_MODE_COOL);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.mode == AC_MODE_COOL, "设置制冷模式");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    ac_set_mode(AC_MODE_HEAT);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.mode == AC_MODE_HEAT, "设置制热模式");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    ac_set_mode(AC_MODE_DRY);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.mode == AC_MODE_DRY, "设置除湿模式");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    ac_set_mode(AC_MODE_FAN);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.mode == AC_MODE_FAN, "设置送风模式");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    // 测试温度设置
    ac_set_temperature(16);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.temperature == 16, "设置温度16度");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    ac_set_temperature(25);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.temperature == 25, "设置温度25度");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    ac_set_temperature(31);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.temperature == 31, "设置温度31度");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    // 测试风速设置
    ac_set_fan_speed(FAN_AUTO);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.fan_level == FAN_AUTO, "设置自动风速");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    ac_set_fan_speed(FAN_LOW);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.fan_level == FAN_LOW, "设置低风速");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    ac_set_fan_speed(FAN_MIDDLE);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.fan_level == FAN_MIDDLE, "设置中风速");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    ac_set_fan_speed(FAN_HIGH);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.fan_level == FAN_HIGH, "设置高风速");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    ac_set_fan_speed(FAN_SLEEP_ON);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.fan_level == FAN_SLEEP_ON, "设置睡眠风速");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    hal_log_info("数值类型setter函数测试完成");
}

// 测试定时功能
void ac_test_timer_functions(void) {
    // ac_status_t test_results;
    
    hal_log_info("--- 测试定时功能 ---");
    
    // 测试定时开功能
    ac_control_scheduled_open(30);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.timer_on_enabled == true && test_status.timer_on_minutes == 30, 
                   "设置定时开300分钟");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    ac_control_scheduled_open(0);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.timer_on_enabled == false, "关闭定时开功能");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    // 测试定时关功能
    ac_control_scheduled_close(60);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.timer_off_enabled == true && test_status.timer_off_minutes == 60, 
                   "设置定时关600分钟");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    ac_control_scheduled_close(0);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.timer_off_enabled == false, "关闭定时关功能");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    // 测试同时设置定时开关
    ac_control_scheduled_open(120);
    ac_control_scheduled_close(180);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.timer_on_enabled == true && test_status.timer_on_minutes == 120 &&
                   test_status.timer_off_enabled == true && test_status.timer_off_minutes == 180,
                   "同时设置定时开1200分钟和定时关1800分钟");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    hal_log_info("定时功能测试完成");
}

// 测试温度补偿功能
void ac_test_temp_compensation(void) {
    // ac_status_t test_status;
    
    hal_log_info("--- 测试温度补偿功能 ---");
    
    // 测试各种温度补偿值
    ac_set_temp_compensation(TEMP_COMPENSATION_MINUS_2);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.temp_compensation == TEMP_COMPENSATION_MINUS_2, "设置温度补偿-2");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    ac_set_temp_compensation(TEMP_COMPENSATION_MINUS_1);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.temp_compensation == TEMP_COMPENSATION_MINUS_1, "设置温度补偿-1");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    ac_set_temp_compensation(TEMP_COMPENSATION_0);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.temp_compensation == TEMP_COMPENSATION_0, "设置温度补偿0");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    ac_set_temp_compensation(TEMP_COMPENSATION_1);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.temp_compensation == TEMP_COMPENSATION_1, "设置温度补偿+1");
    ac_send_protocol();
    vTaskDelay(1000 / portTICK_PERIOD_MS);
    
    ac_set_temp_compensation(TEMP_COMPENSATION_2);
    ac_get_current_status(&test_status);
    AC_TEST_ASSERT(test_status.temp_compensation == TEMP_COMPENSATION_2, "设置温度补偿+2");
    
    
    hal_log_info("温度补偿功能测试完成");
}

// 显示测试结果
void ac_test_show_results(void) {
    hal_log_info("=== 测试结果统计 ===");
    hal_log_info("总测试数量: %d", test_results.total_tests);
    hal_log_info("通过测试: %d", test_results.passed_tests);
    hal_log_info("失败测试: %d", test_results.failed_tests);
    
    if (test_results.failed_tests == 0) {
        hal_log_info("🎉 所有测试通过！");
    } else {
        hal_log_err("❌ 有 %d 个测试失败", test_results.failed_tests);
    }
    
    float success_rate = (float)test_results.passed_tests / test_results.total_tests * 100.0f;
    hal_log_info("测试通过率: %.1f%%", success_rate);
}

// 打印空调状态
void ac_test_print_status(void) {
    // if (test_status == NULL) return;
    
    hal_log_info("=== 当前空调状态 ===");
    hal_log_info("电源: %s", test_status.power ? "开" : "关");
    hal_log_info("模式: %d", test_status.mode);
    hal_log_info("温度: %d°C", test_status.temperature);
    hal_log_info("风速: %d", test_status.fan_level);
    hal_log_info("上下扫风: %s", test_status.swing_vertical ? "开" : "关");
    hal_log_info("左右扫风: %s", test_status.swing_horizontal ? "开" : "关");
    hal_log_info("ECO模式: %s", test_status.eco_mode ? "开" : "关");
    hal_log_info("显示: %s", test_status.display ? "开" : "关");
    hal_log_info("健康模式: %s", test_status.health_mode ? "开" : "关");
    hal_log_info("强力模式: %s", test_status.strong_mode ? "开" : "关");
    hal_log_info("人感功能: %s", test_status.human_sensing ? "开" : "关");
    hal_log_info("自清洁: %s", test_status.self_cleaning ? "开" : "关");
    hal_log_info("电辅热: %s", test_status.auxiliary_heat ? "开" : "关");
    hal_log_info("定时开: %s (%d分钟)", test_status.timer_on_enabled ? "开" : "关", test_status.timer_on_minutes);
    hal_log_info("定时关: %s (%d分钟)", test_status.timer_off_enabled ? "开" : "关", test_status.timer_off_minutes);
    hal_log_info("温度补偿: %d", test_status.temp_compensation);
}

// 比较两个状态是否相同
bool ac_test_compare_status(const ac_status_t *expected, const ac_status_t *actual) {
    if (expected == NULL || actual == NULL) return false;
    
    return memcmp(expected, actual, sizeof(ac_status_t)) == 0;
}