cmake_minimum_required(VERSION 3.16)
set(PROJECT_VER "0.17.0")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(adsb_p4)

# Instrument only the pinned ESP-IDF kernel and only for explicit bench builds.
if(ADSB_PROFILE)
    if(CONFIG_FREERTOS_SMP OR CONFIG_SYSVIEW_ENABLE OR NOT CONFIG_ESP_TIMER_IN_IRAM)
        message(FATAL_ERROR "Decoder profiling requires the qualified IDF kernel and IRAM timer")
    endif()
    idf_component_get_property(kernel freertos COMPONENT_LIB)
    idf_component_get_property(app main COMPONENT_LIB)
    set_property(SOURCE "$ENV{IDF_PATH}/components/freertos/FreeRTOS-Kernel/tasks.c"
        TARGET_DIRECTORY ${kernel} APPEND PROPERTY COMPILE_OPTIONS "-include${CMAKE_CURRENT_SOURCE_DIR}/main/system/profile.h")
    target_compile_definitions(${app} PRIVATE ADSB_PROFILE=1)
endif()
