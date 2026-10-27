idf_component_register(
    SRCS "app_main.c" "app_state.c" "network.c" "session.c" "v2v_client.c"
         "aec_processor.c"
         "translation_protocol.c" "media.c" "usb_audio.c" "pcm_ring.c"
         "subtitles.c"
         "usb_capture.c" "ui.c" "agora_auth.c" "agora_signaling.c" "webrtc.c"
    INCLUDE_DIRS "."
    REQUIRES esp-mosaico-bsp esp_webrtc esp_peer av_render media_lib_utils
             esp_capture esp_audio_codec esp_codec_dev usb_device_uac
             esp_event esp_wifi esp_netif esp_http_client esp_timer esp_app_format
             nvs_flash espressif__cjson espressif__esp-sr mbedtls lwip console)

# Preserve the UAC component's internal stream reset before our lifecycle hooks.
idf_component_get_property(uac_lib espressif__usb_device_uac COMPONENT_LIB)
target_compile_definitions(${uac_lib} PRIVATE
    tud_mount_cb=uac_device_mount_cb
    tud_umount_cb=uac_device_umount_cb
    tud_suspend_cb=uac_device_suspend_cb
    tud_resume_cb=uac_device_resume_cb)

