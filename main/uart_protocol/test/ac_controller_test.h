#ifndef __AC_CONTROLLER_TEST_H__
#define __AC_CONTROLLER_TEST_H__

#include <stdint.h>
#include <stdbool.h>
#include "../air_controller.h"

#ifdef __cplusplus
extern "C" {
#endif

// 测试结果统计
typedef struct {
    uint32_t total_tests;
    uint32_t passed_tests;
    uint32_t failed_tests;
} test_result_t;

// 测试函数声明
void ac_test_init(void);
void ac_test_run_all_tests(void);

// 布尔类型setter函数测试
void ac_test_boolean_setters(void);

// 数值类型setter函数测试
void ac_test_numeric_setters(void);

// 定时功能测试
void ac_test_timer_functions(void);

// 温度补偿功能测试
void ac_test_temp_compensation(void);

// IR数据生成和发送测试
// void ac_test_ir_generation_and_send(void);

// 测试结果显示
void ac_test_show_results(void);

// 测试辅助函数
void ac_test_print_status(void);
bool ac_test_compare_status(const ac_status_t *expected, const ac_status_t *actual);

#ifdef __cplusplus
}
#endif

#endif // __AC_CONTROLLER_TEST_H__