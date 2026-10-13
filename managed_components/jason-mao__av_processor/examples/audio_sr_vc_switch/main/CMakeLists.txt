set(COMPONENT_SRCS "main.c")
set(COMPONENT_ADD_INCLUDEDIRS .)
set(REQUIRES av_processor esp_board_manager_adapter console esp_driver_uart)

register_component()
