cmake_minimum_required(VERSION 3.16)
set(PROJECT_VER "v10")
set(EXTRA_COMPONENT_DIRS
    "${CMAKE_CURRENT_LIST_DIR}/third_party/esp-mosaico-bsp/components/esp-mosaico-bsp"
    "${CMAKE_CURRENT_LIST_DIR}/third_party/esp-webrtc-solution/components/esp_peer"
    "${CMAKE_CURRENT_LIST_DIR}/third_party/esp-webrtc-solution/components/esp_webrtc"
    "${CMAKE_CURRENT_LIST_DIR}/third_party/esp-webrtc-solution/components/av_render"
    "${CMAKE_CURRENT_LIST_DIR}/third_party/esp-webrtc-solution/components/media_lib_utils"
    "${CMAKE_CURRENT_LIST_DIR}/third_party/esp-webrtc-solution/components/webrtc_utils")
option(MOSAICO_MEETING_CLOUD_3A "Use RTSA cloud 3A in channels that capture the onboard microphone" ON)
if(MOSAICO_MEETING_CLOUD_3A)
    set(MOSAICO_AOSL_DIR "" CACHE PATH "Path to the ESP-IDF AOSL component")
    set(MOSAICO_RTSA_SDK_DIR "${CMAKE_CURRENT_LIST_DIR}/.tools/rtsa-s31/agora_rtsa_sdk/agora_sdk"
        CACHE PATH "Path to the ESP32-S31 RTSA agora_sdk directory")
    if(NOT EXISTS "${MOSAICO_AOSL_DIR}/CMakeLists.txt" OR
       NOT EXISTS "${MOSAICO_RTSA_SDK_DIR}/lib/riscv32/libagora-rtc-sdk.a")
        message(FATAL_ERROR "Cloud 3A requires the ESP32-S31 RTSA SDK and -D MOSAICO_AOSL_DIR")
    endif()
    list(APPEND EXTRA_COMPONENT_DIRS "${MOSAICO_AOSL_DIR}")
    set(COMPONENTS main aosl)
endif()
set(SDKCONFIG_DEFAULTS "sdkconfig.defaults")
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.local")
    list(APPEND SDKCONFIG_DEFAULTS "sdkconfig.local")
endif()
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)
project(mosaico_translator)
if(MOSAICO_MEETING_CLOUD_3A)
    idf_component_get_property(aosl_lib aosl COMPONENT_LIB)
    # AOSL deliberately truncates task names to the FreeRTOS limit.
    target_compile_options(${aosl_lib} PRIVATE -Wno-error=format-truncation)
endif()

