# Board information output
message(STATUS "Selected Board: esp32_s3_korvo2_v3")
message(STATUS "Board Path: /home/xutao/workspace-20/av_processor_v2/examples/audio_policy_player/managed_components/espressif__esp_board_manager/boards/esp32_s3_korvo2_v3")

idf_component_register(
    SRC_DIRS "." "../../managed_components/espressif__esp_board_manager/boards/esp32_s3_korvo2_v3"
    INCLUDE_DIRS "." "../../managed_components/espressif__esp_board_manager/boards/esp32_s3_korvo2_v3"
    REQUIRES esp_board_manager
)

# This is equivalent to adding WHOLE_ARCHIVE option to the idf_component_register call above:
idf_component_set_property(${COMPONENT_NAME} WHOLE_ARCHIVE TRUE)
