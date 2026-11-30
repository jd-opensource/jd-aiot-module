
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

# esp-dl (WakeNet10 via esp-sr 2.5.3): GCC treats non-C typedef linkage as error
if(TARGET idf::espressif__esp-dl)
    get_target_property(esp_dl_lib idf::espressif__esp-dl ALIASED_TARGET)
    if(esp_dl_lib)
        target_compile_options(${esp_dl_lib} PRIVATE "-Wno-error=non-c-typedef-for-linkage")
    endif()
endif()

# Note: periph_adc.c needs a local SOC_ADC_CHANNEL_NUM shim for IDF 6.x
# (see managed_components/.../periph_adc/periph_adc.c). Re-apply after component refresh.
