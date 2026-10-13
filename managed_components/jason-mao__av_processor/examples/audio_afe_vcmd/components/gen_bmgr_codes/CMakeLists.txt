# Board information output
message(STATUS "Selected Board: esp32_s31_korvo1")
message(STATUS "Board Path: /home/xutao/workspace-20/av_processor_v2/examples/audio_afe/managed_components/espressif__esp_board_manager/boards/esp32_s31_korvo1")

idf_component_register(
    SRC_DIRS "." "../../../audio_afe/managed_components/espressif__esp_board_manager/boards/esp32_s31_korvo1"
    INCLUDE_DIRS "." "../../../audio_afe/managed_components/espressif__esp_board_manager/boards/esp32_s31_korvo1"
    REQUIRES esp_board_manager
)

# This is equivalent to adding WHOLE_ARCHIVE option to the idf_component_register call above:
idf_component_set_property(${COMPONENT_NAME} WHOLE_ARCHIVE TRUE)
