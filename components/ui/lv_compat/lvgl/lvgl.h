/* 兼容垫片：SquareLine 9.x 导出用 #include "lvgl/lvgl.h"，而 ESP-IDF 的 lvgl 组件按 "lvgl.h" 引入。
 * 这里把 lvgl/lvgl.h 转发到真正的 lvgl.h，避免改动 SquareLine 生成代码(重导出也不受影响)。 */
#pragma once
#include <lvgl.h>   /* 用尖括号:只搜 -I 路径,避免双引号搜到本文件自身(本文件也叫 lvgl.h) */
