# ESP32C3 空调控制器测试框架

## 概述

这是一个完整的ESP32C3空调控制器测试框架，用于测试所有的setter函数和IR数据生成功能。

## 文件结构

```
main/uart_protocol/test/
├── ac_controller_test.h       # 测试框架头文件
├── ac_controller_test.c       # 测试框架实现文件
├── test_main.c               # 测试主函数
├── CMakeLists.txt           # 构建配置文件
└── README.md               # 说明文档
```

## 测试功能

### 1. 布尔类型setter函数测试
- 电源开关 (AC_CMD_POWER)
- 上下扫风 (AC_CMD_SWING_VERTICAL)
- 左右扫风 (AC_CMD_SWING_HORIZONTAL)
- ECO模式 (AC_CMD_ECO_MODE)
- 显示功能 (AC_CMD_DISPLAY)
- 健康模式 (AC_CMD_HEALTH_MODE)
- 强力模式 (AC_CMD_STRONG_MODE)
- 人感功能 (AC_CMD_HUMAN_SENSING)
- 自清洁模式 (AC_CMD_SELF_CLEANING)
- 电辅热功能 (AC_CMD_AUXILIARY_HEAT)

### 2. 数值类型setter函数测试
- 模式设置 (自动、制冷、制热、除湿、送风)
- 温度设置 (16°C - 31°C)
- 风速设置 (自动、低、中、高、睡眠)

### 3. 定时功能测试
- 定时开功能测试
- 定时关功能测试
- 同时设置定时开关测试

### 4. 温度补偿功能测试
- 温度补偿值测试 (-2, -1, 0, +1, +2)

### 5. IR数据生成和发送测试
- IR数据生成验证
- UART发送模拟测试
- 完整状态设置测试

## 使用方法

### 方法1: 在现有main.c中调用测试

在你的main.c文件中添加：

```c
#include "uart_protocol/test/ac_controller_test.h"

void app_main(void) {
    // 你的初始化代码...
    
    // 启动空调控制器测试
    start_ac_controller_test();
    
    // 其他代码...
}
```

### 方法2: 独立运行测试

如果需要独立运行测试，可以将test_main.c中的`app_main_test`重命名为`app_main`：

```c
void app_main(void) {
    hal_log_info("=== ESP32C3 空调控制器测试程序 ===");
    
    // 启动测试
    start_ac_controller_test();
    
    // 保持主任务运行
    while (1) {
        vTaskDelay(10000 / portTICK_PERIOD_MS);
    }
}
```

## 测试输出

测试运行时会输出详细的日志信息，包括：

- 每个测试用例的执行状态 ([PASS]/[FAIL])
- 测试过程中的详细信息
- 生成的IR数据内容
- 最终的测试统计结果

示例输出：
```
=== 空调控制器测试开始 ===
开始测试布尔类型setter函数...
[PASS] 设置电源开启
[PASS] 设置电源关闭
...
=== 测试结果统计 ===
总测试数量: 45
通过测试: 45
失败测试: 0
🎉 所有测试通过！
测试通过率: 100.0%
```

## 注意事项

1. 确保hal_log组件已正确配置
2. 确保UART功能已正确初始化
3. 测试运行需要约8KB的栈空间
4. 测试完成后会自动删除测试任务

## 编译配置

确保在项目的CMakeLists.txt中包含测试组件：

```cmake
set(EXTRA_COMPONENT_DIRS "main/uart_protocol/test")
```

## 自定义测试

如果需要添加新的测试用例，可以：

1. 在`ac_controller_test.h`中添加新的测试函数声明
2. 在`ac_controller_test.c`中实现测试函数
3. 在`ac_test_run_all_tests()`中调用新的测试函数
4. 使用`AC_TEST_ASSERT`宏进行测试断言

## 故障排除

如果测试失败，请检查：

1. 空调控制器初始化是否正确
2. UART通信是否正常
3. hal_log日志级别设置
4. 内存分配是否充足