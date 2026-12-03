cmake_minimum_required(VERSION 3.21)

project(joytool_qt VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Gate 0 版只链接主窗口用得到的模块；core/ 与 ui/pages/ 在 Gate 2、Gate 3 加进来。
find_package(Qt6 6.8 REQUIRED COMPONENTS Core Gui Widgets Network SerialPort)
qt_standard_project_setup()

qt_add_executable(joytool_qt WIN32
    app/main.cpp
    app/MainWindow.h
    app/MainWindow.cpp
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
