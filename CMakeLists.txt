cmake_minimum_required(VERSION 3.16)

# 设置 ESP-IDF 组件目录
# set(EXTRA_COMPONENT_DIRS ${CMAKE_CURRENT_LIST_DIR}/managed_components)

# 包含 ESP-IDF 项目配置
include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# 设置项目名称
project(voice_websocket)

# 启用蓝牙组件
idf_build_set_property(COMPILE_DEFINITIONS "-DCONFIG_BT_ENABLED=1" APPEND)
idf_build_set_property(COMPILE_DEFINITIONS "-DCONFIG_BTDM_CTRL_MODE_BLE_ONLY=1" APPEND)

# 添加全局包含路径
include_directories(
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    $ENV{IDF_PATH}/components
    $ENV{IDF_PATH}/components/bt/include
    $ENV{IDF_PATH}/components/bt/host/bluedroid/api/include
    $ENV{IDF_PATH}/components/esp_event/include
    $ENV{IDF_PATH}/components/esp_common/include
    $ENV{IDF_PATH}/components/esp_system/include
    $ENV{IDF_PATH}/components/freertos/FreeRTOS-Kernel/include
    $ENV{IDF_PATH}/components/nvs_flash/include
)
