
set(SOURCES
    # Board specific sources
    board/adc.c
    board/console.c
    board/gpio.c
    board/hard_pwm.c
    board/host_watch.c
    board/i2c.c
    board/internal.c
    board/spi.c
    board/timer.c
    # Klipper sources
    klipper/src/adccmds.c
    klipper/src/basecmd.c
    klipper/src/buttons.c
    klipper/src/command.c
    klipper/src/debugcmds.c
    klipper/src/endstop.c
    klipper/src/gpiocmds.c
    klipper/src/i2ccmds.c
    klipper/src/i2c_software.c
    klipper/src/initial_pins.c
    klipper/src/lcd_hd44780.c
    klipper/src/lcd_st7920.c
    klipper/src/neopixel.c
    klipper/src/pulse_counter.c
    klipper/src/pwmcmds.c
    klipper/src/sched.c
    klipper/src/sensor_adxl345.c
    klipper/src/sensor_angle.c
    klipper/src/sensor_bulk.c
    klipper/src/sensor_ldc1612.c
    klipper/src/sensor_lis2dw.c
    klipper/src/sensor_mpu9250.c
    klipper/src/spicmds.c
    klipper/src/spi_software.c
    klipper/src/stepper.c
    klipper/src/thermocouple.c
    klipper/src/tmcuart.c
    klipper/src/trsync.c
    klipper/src/generic/alloc.c
    klipper/src/generic/crc16_ccitt.c
    klipper/src/generic/serial_irq.c
    klipper/src/generic/timer_irq.c
)

find_package(Python3 REQUIRED COMPONENTS Interpreter)

set(EXTRACT_SCRIPT ${CMAKE_CURRENT_SOURCE_DIR}/extract_compile_time_requests.py)
set(CTR_FILE ${CMAKE_CURRENT_BINARY_DIR}/compile_time_request.c)

idf_component_register(
    SRCS ${SOURCES}
    INCLUDE_DIRS
        klipper/src
        klipper/src/generic
        .
        board
    REQUIRES driver esp_adc vfs esp_system
)

# Force-included first in every Klipper file, see the header for the reason
target_compile_options(${COMPONENT_LIB} PRIVATE
    -include "${CMAKE_CURRENT_SOURCE_DIR}/board/idf_compat.h")

# Let board/host_watch.c see each message from the host
target_link_options(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=command_dispatch"
    "-Wl,--wrap=command_finalize_config"
    # Turn off the outputs first when the firmware crashes (board/gpio.c)
    "-Wl,--wrap=esp_panic_handler")

# compile_time_request.c is generated from the compiled Klipper objects, so it
# must be built after them. Keep it in a library of its own: a single build is
# then enough, and it is generated again whenever a Klipper file changes.
#
# generic/serial_irq.c always reports a baud rate. Leave it out on USB, like the
# other Klipper USB boards: the host would take the link for a slow one, get
# negative round trip times and a wrong clock, and send commands too late
# ("Timer too close").
set(EXTRACT_OPTIONS)
if(CONFIG_KLIPPER_CONSOLE_USB_CDC)
    list(APPEND EXTRACT_OPTIONS --skip-constant SERIAL_BAUD)
endif()
add_custom_command(
    OUTPUT ${CTR_FILE}
    BYPRODUCTS
        ${CMAKE_CURRENT_BINARY_DIR}/compile_time_request.txt
        ${CMAKE_CURRENT_BINARY_DIR}/klipper.dict
    COMMAND ${Python3_EXECUTABLE} ${EXTRACT_SCRIPT}
        ${CMAKE_CURRENT_BINARY_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${COMPONENT_LIB}
        "${CMAKE_C_COMPILER};${CMAKE_ASM_COMPILER};${CMAKE_LINKER};${CMAKE_OBJCOPY};${CMAKE_OBJDUMP};${CMAKE_STRIP}"
        --python ${Python3_EXECUTABLE}
        --objcopy ${CMAKE_OBJCOPY}
        ${EXTRACT_OPTIONS}
    DEPENDS
        ${COMPONENT_LIB}
        $<TARGET_FILE:${COMPONENT_LIB}>
        ${EXTRACT_SCRIPT}
        ${CMAKE_CURRENT_SOURCE_DIR}/klipper/scripts/buildcommands.py
    WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
    COMMENT "Generating compile_time_request.c from object files"
    VERBATIM
)
add_library(klipper_ctr STATIC ${CTR_FILE})
target_link_libraries(klipper_ctr PRIVATE ${COMPONENT_LIB})
target_link_libraries(${COMPONENT_LIB} INTERFACE klipper_ctr)