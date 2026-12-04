cmake_minimum_required(VERSION 3.21)

project(joytool_qt VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Qt6 6.8 REQUIRED COMPONENTS Core Gui Widgets Network SerialPort WebSockets Test)
qt_standard_project_setup()

enable_testing()

# core/ 只放不依赖界面的库：允许 QtCore/QtNetwork/QtSerialPort，禁止 QtWidgets。
file(GLOB_RECURSE JOYTOOL_CORE_SOURCES CONFIGURE_DEPENDS core/*.cpp core/*.h)
foreach(source IN LISTS JOYTOOL_CORE_SOURCES)
    file(READ "${source}" source_text)
    if(source_text MATCHES "QtWidgets")
        message(FATAL_ERROR "core/ 不许引用 QtWidgets：${source}")
    endif()
endforeach()

if(JOYTOOL_CORE_SOURCES)
    add_library(joytool_core STATIC ${JOYTOOL_CORE_SOURCES})
    target_include_directories(joytool_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/core)
    target_link_libraries(joytool_core PUBLIC Qt6::Core Qt6::Network Qt6::SerialPort Qt6::WebSockets)
endif()

# 页面与公共控件也走 glob：各页 owner 新增文件后不用抢改这份 CMakeLists（重跑配置即可）。
file(GLOB_RECURSE JOYTOOL_UI_SOURCES CONFIGURE_DEPENDS ui/*.cpp ui/*.h)

qt_add_executable(joytool_qt WIN32
    app/main.cpp
    app/MainWindow.h
    app/MainWindow.cpp
    ${JOYTOOL_UI_SOURCES}
)

# 主题写进资源，程序不依赖运行目录里的 qss 文件
qt_add_resources(joytool_qt "joystyle"
    PREFIX "/"
    BASE "ui"
    FILES ui/theme.qss
)

target_include_directories(joytool_qt PRIVATE
    app
    ui
)

target_link_libraries(joytool_qt PRIVATE
    Qt6::Widgets
    Qt6::Network
    Qt6::SerialPort
)

if(TARGET joytool_core)
    target_link_libraries(joytool_qt PRIVATE joytool_core)
endif()

# 每个 tests/*.cpp 编译成一个 Qt Test 可执行文件，直接进 ctest。
file(GLOB_RECURSE JOYTOOL_TEST_SOURCES CONFIGURE_DEPENDS tests/*.cpp)
if(JOYTOOL_TEST_SOURCES AND TARGET joytool_core)
    foreach(test_source IN LISTS JOYTOOL_TEST_SOURCES)
        get_filename_component(test_name "${test_source}" NAME_WE)
        add_executable(${test_name} ${test_source})
        target_link_libraries(${test_name} PRIVATE joytool_core Qt6::Test)
        target_include_directories(${test_name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
        add_test(NAME ${test_name} COMMAND ${test_name})
    endforeach()
endif()
