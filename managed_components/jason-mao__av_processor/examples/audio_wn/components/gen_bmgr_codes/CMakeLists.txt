# Board information output
message(STATUS "Selected Board: esp_hi_skill")
message(STATUS "Board Path: /home/xutao/workspace-20/av_processor_v2/examples/audio_wn/components/esp_hi_skill")

idf_component_register(
    SRC_DIRS "." "../esp_hi_skill"
    INCLUDE_DIRS "." "../esp_hi_skill"
    REQUIRES esp_board_manager
)

# This is equivalent to adding WHOLE_ARCHIVE option to the idf_component_register call above:
idf_component_set_property(${COMPONENT_NAME} WHOLE_ARCHIVE TRUE)
