# The following lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.5)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

project(audio_afe)

# esp_video: fail0/fail1 labels are unused when all video devices are disabled (GCC -Werror=unused-label)
if(TARGET idf::espressif__esp_video)
    get_target_property(esp_video_lib idf::espressif__esp_video ALIASED_TARGET)
    if(esp_video_lib)
        target_compile_options(${esp_video_lib} PRIVATE "-Wno-error=unused-label")
    endif()
endif()
