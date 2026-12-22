if(NOT IDF_TARGET STREQUAL "esp32s31")
    message(FATAL_ERROR "The cloud 3A RTSA SDK is built for ESP32-S31 RISC-V")
endif()

include("${MOSAICO_RTSA_SDK_DIR}/porting/mbedtls_wrapper/CMakeLists.txt")
set(rtsa_wrapper_sources)
foreach(source IN LISTS RTSA_CRYPTO_WRAPPER_SOURCES)
    get_filename_component(filename "${source}" NAME)
    if(filename MATCHES "^rtsa_mbedtls_(cipher|md|kdf)\\.c$")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}")
        file(READ "${source}" content)
        # ESP-IDF 6.2 exposes the legacy adapter functions through its Mbed TLS 4 headers.
        string(PREPEND content "#include \"mbedtls/build_info.h\"\n")
        string(REPLACE "mbedtls/cipher.h" "mbedtls/private/cipher.h" content "${content}")
        string(REPLACE "#include \"mbedtls/hkdf.h\"" "" content "${content}")
        string(REPLACE "#include \"mbedtls/pkcs5.h\"" "#include \"mbedtls/private/pkcs5.h\"" content "${content}")
        string(REPLACE "mbedtls_pkcs5_pbkdf2_hmac(native_ctx,"
            "mbedtls_pkcs5_pbkdf2_hmac_ext(mbedtls_md_get_type(mbedtls_md_info_from_ctx(native_ctx)),"
            content "${content}")
        set(source "${CMAKE_CURRENT_BINARY_DIR}/rtsa-wrapper/${filename}")
        file(CONFIGURE OUTPUT "${source}" CONTENT "${content}" @ONLY)
    endif()
    list(APPEND rtsa_wrapper_sources "${source}")
endforeach()

add_library(mosaico_rtsa_wrapper STATIC ${rtsa_wrapper_sources})
target_include_directories(mosaico_rtsa_wrapper PRIVATE
    "${RTSA_CRYPTO_WRAPPER_INCLUDES}" "${RTSA_CRYPTO_WRAPPER_ROOT}/src")
target_compile_definitions(mosaico_rtsa_wrapper PRIVATE ${RTSA_CRYPTO_WRAPPER_DEFINITIONS})
target_link_libraries(mosaico_rtsa_wrapper PRIVATE idf::mbedtls)

idf_component_get_property(esp_audio_codec_dir espressif__esp_audio_codec COMPONENT_DIR)
idf_build_get_property(rtsa_python PYTHON)
set(rtsa_archive "${MOSAICO_RTSA_SDK_DIR}/lib/riscv32/libagora-rtc-sdk.a")
set(esp_audio_codec_archive "${esp_audio_codec_dir}/lib/${IDF_TARGET}/libesp_audio_codec.a")
set(rtsa_prepare "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/prepare_rtsa_archive.py")
set(rtsa_link_archive "${CMAKE_CURRENT_BINARY_DIR}/rtsa-link/libagora-rtc-sdk.a")
add_custom_command(OUTPUT "${rtsa_link_archive}"
    COMMAND "${rtsa_python}" "${rtsa_prepare}"
        "${CMAKE_NM}" "${CMAKE_OBJCOPY}" "${rtsa_archive}"
        "${esp_audio_codec_archive}" "${rtsa_link_archive}"
    DEPENDS "${rtsa_prepare}" "${rtsa_archive}" "${esp_audio_codec_archive}"
    VERBATIM)
add_custom_target(mosaico_rtsa_archive DEPENDS "${rtsa_link_archive}")
add_prebuilt_library(mosaico_rtsa "${rtsa_link_archive}"
    REQUIRES aosl mbedtls)
add_dependencies(mosaico_rtsa mosaico_rtsa_archive)
target_link_libraries(mosaico_rtsa INTERFACE mosaico_rtsa_wrapper idf::aosl)
target_link_libraries(${COMPONENT_LIB} PRIVATE mosaico_rtsa)
target_include_directories(${COMPONENT_LIB} PRIVATE "${MOSAICO_RTSA_SDK_DIR}/include")
target_compile_definitions(${COMPONENT_LIB} PRIVATE MOSAICO_MEETING_CLOUD_3A=1)
