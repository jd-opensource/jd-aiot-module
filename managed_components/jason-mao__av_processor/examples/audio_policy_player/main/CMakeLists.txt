set(COMPONENT_SRCS "main.c")
set(COMPONENT_ADD_INCLUDEDIRS .)
set(REQUIRES av_processor esp_board_manager_adapter esp_driver_uart console nvs_flash esp_event esp_netif esp_wifi)

register_component()
