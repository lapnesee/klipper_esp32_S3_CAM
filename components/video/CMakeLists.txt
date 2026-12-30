if(CONFIG_KLIPPER_VIDEO)
    set(SOURCES camera.c network.c settings.c video.c web.c)
endif()

idf_component_register(
    SRCS ${SOURCES}
    INCLUDE_DIRS include
    EMBED_TXTFILES index.html
    PRIV_REQUIRES app_update esp_app_format esp_driver_gpio esp_event esp_http_server esp_netif esp_timer
                  esp_wifi json mbedtls nvs_flash pthread)
