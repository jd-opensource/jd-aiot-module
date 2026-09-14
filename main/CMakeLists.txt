# Near-wake arbitration: compiled in only when enabled (Kconfig
# NEAR_WAKE_ENABLE_DEFAULT); when off, ai_cloud falls back to APP_EVT_WAKEUP.
# Read sdkconfig directly instead of the CONFIG_* CMake variable: component
# requirements are scanned in a separate cmake process BEFORE Kconfig vars are
# loaded, so an if(CONFIG_..) would evaluate false there and drop the
# dependency. Use CMAKE_CURRENT_LIST_DIR (works in both passes); CMAKE_SOURCE_DIR
# points at the build dir during the scan.
set(NEAR_WAKE_REQUIRES "")
file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/../sdkconfig" _near_wake_line REGEX "^CONFIG_NEAR_WAKE_ENABLE_DEFAULT=")
if(_near_wake_line MATCHES "=y")
    list(APPEND NEAR_WAKE_REQUIRES svc_near_wake)
endif()

idf_component_register(
    SRCS
        "app_main.c"
    INCLUDE_DIRS
        "."
    REQUIRES
        app_core
        joyinside_log
        joyinside_util
        app_system
        svc_dev_info
        svc_wifi
        svc_ble
        svc_at_uart
        svc_audio
        svc_audio_record
        ${NEAR_WAKE_REQUIRES}
        svc_ai_cloud
        svc_iot_cloud
        svc_monitor
        esp_driver_gpio
        spiffs
)
