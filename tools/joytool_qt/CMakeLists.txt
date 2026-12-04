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
# 单独编成一个静态库，界面单测才能直接链它。
# 主窗口外壳（app/MainWindow.*）也编进这个库：界面单测要能直接构造它，才能验
# 「导航栏与发送面板联动」(FB-480/502)；可执行文件只剩 app/main.cpp。
file(GLOB_RECURSE JOYTOOL_UI_SOURCES CONFIGURE_DEPENDS ui/*.cpp ui/*.h)
set(JOYTOOL_SHELL_SOURCES app/MainWindow.cpp app/MainWindow.h)
if(JOYTOOL_UI_SOURCES)
    add_library(joytool_ui STATIC ${JOYTOOL_UI_SOURCES} ${JOYTOOL_SHELL_SOURCES})
    target_include_directories(joytool_ui PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/ui)
    target_include_directories(joytool_ui PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/app)
    target_link_libraries(joytool_ui PUBLIC Qt6::Widgets)
    if(TARGET joytool_core)
        target_link_libraries(joytool_ui PUBLIC joytool_core)
    endif()
endif()

qt_add_executable(joytool_qt WIN32
    app/main.cpp
)

# 主题与初始数据写进资源，程序不依赖运行目录里的文件（首次运行再从资源生成到程序目录）
qt_add_resources(joytool_qt "joystyle"
    PREFIX "/"
    BASE "ui"
    FILES ui/theme.qss
)

# 初始命令表与产测配置模板：字节与 Python 版 app 目录里的同名文件一致
qt_add_resources(joytool_qt "joydata"
    PREFIX "/"
    BASE "resources"
    FILES
        resources/commands.json
        resources/factory_config.json
)

target_include_directories(joytool_qt PRIVATE app)
target_link_libraries(joytool_qt PRIVATE Qt6::Widgets Qt6::Network Qt6::SerialPort)

if(TARGET joytool_core)
    target_link_libraries(joytool_qt PRIVATE joytool_core)
endif()
if(TARGET joytool_ui)
    target_link_libraries(joytool_qt PRIVATE joytool_ui)
endif()

# 每个 tests/*.cpp 编译成一个 Qt Test 可执行文件，直接进 ctest（纯逻辑，只链 core）。
file(GLOB JOYTOOL_TEST_SOURCES CONFIGURE_DEPENDS tests/*.cpp)
if(JOYTOOL_TEST_SOURCES AND TARGET joytool_core)
    foreach(test_source IN LISTS JOYTOOL_TEST_SOURCES)
        get_filename_component(test_name "${test_source}" NAME_WE)
        add_executable(${test_name} ${test_source})
        target_link_libraries(${test_name} PRIVATE joytool_core Qt6::Test)
        target_include_directories(${test_name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
        add_test(NAME ${test_name} COMMAND ${test_name})
    endforeach()
endif()

# tests/gui/*.cpp 是界面单测：链 joytool_ui，用 offscreen 平台跑，不需要真实显示器。
file(GLOB_RECURSE JOYTOOL_GUI_TEST_SOURCES CONFIGURE_DEPENDS tests/gui/*.cpp)
if(JOYTOOL_GUI_TEST_SOURCES AND TARGET joytool_ui)
    foreach(test_source IN LISTS JOYTOOL_GUI_TEST_SOURCES)
        get_filename_component(test_name "${test_source}" NAME_WE)
        add_executable(${test_name} ${test_source})
        target_link_libraries(${test_name} PRIVATE joytool_ui Qt6::Test Qt6::Widgets)
        # 界面单测要构造主窗口外壳，所以 app 目录也进它的头文件搜索路径
        target_include_directories(${test_name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/app)
        add_test(NAME ${test_name} COMMAND ${test_name})
        set_tests_properties(${test_name} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endforeach()
endif()

# Gate 4 真机验收探针：手动运行（需要真板子与真实串口），故意不进 ctest。
add_executable(gate4_probe tests/manual/gate4_probe.cpp)
target_link_libraries(gate4_probe PRIVATE joytool_ui Qt6::Widgets Qt6::Network Qt6::SerialPort)
target_include_directories(gate4_probe PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/app)
qt_add_resources(gate4_probe "probe_style"
    PREFIX "/"
    BASE "ui"
    FILES ui/theme.qss
)
qt_add_resources(gate4_probe "probe_data"
    PREFIX "/"
    BASE "resources"
    FILES resources/commands.json
)
