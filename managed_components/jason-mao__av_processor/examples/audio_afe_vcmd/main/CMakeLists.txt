set(COMPONENT_SRCS "main.c")
set(COMPONENT_ADD_INCLUDEDIRS .)
set(REQUIRES av_processor esp_board_manager_adapter esp_driver_uart nvs_flash spiffs)

register_component()

spiffs_create_partition_image(spiffs_data ../../audio_afe/spiffs FLASH_IN_PROJECT)
