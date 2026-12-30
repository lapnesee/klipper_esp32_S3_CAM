idf_component_register(SRCS "outputs_off.c" PRIV_REQUIRES hal soc esp_rom)

# The bootloader does not know the options of the project: read them directly
idf_build_get_property(sdkconfig SDKCONFIG)
file(STRINGS "${sdkconfig}" cam_pins REGEX "^CONFIG_KLIPPER_ESP32S3_CAM_PINS=y")
if(cam_pins)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_KLIPPER_ESP32S3_CAM_PINS=1)
endif()
