#pragma once
// Pins that the board needs for something else, and how to turn off the others.
// Also used by the bootloader (bootloader_components/outputs_off).

#include "esp_rom_gpio.h" // esp_rom_gpio_connect_out_signal
#include "hal/gpio_ll.h" // gpio_ll_output_disable
#include "soc/gpio_sig_map.h" // SIG_GPIO_OUT_IDX
#include "soc/io_mux_reg.h" // PIN_FUNC_GPIO
#include "soc/uart_pins.h" // U0TXD_GPIO_NUM

// Pins FIRST to LAST as a bit mask
#define PINS(FIRST, LAST) (BIT64((LAST) + 1) - BIT64(FIRST))

#ifdef CONFIG_KLIPPER_ESP32S3_CAM_PINS
// ESP32-S3-CAM boards with the camera wired as in CAMERA_MODEL_ESP32S3_EYE
#define CAMERA_PINS (PINS(4, 13) | PINS(15, 18))
// Boot mode (0, 3, 45, 46), native USB (19, 20), flash and octal PSRAM (26 to
// 37), SD card (38 to 40), UART0 (43, 44) and RGB LED (48)
#define BOARD_PINS (PINS(0, 0) | PINS(3, 3) | PINS(19, 20) | PINS(26, 40) \
                    | PINS(43, 46) | PINS(48, 48))
#else
#define CAMERA_PINS 0
// The ESP-IDF logs use UART0
#define BOARD_PINS (BIT64(U0TXD_GPIO_NUM) | BIT64(U0RXD_GPIO_NUM))
#endif

// Stop driving a pin and pull it to ground, which is the "off" state of a
// MOSFET or relay board. Driving it low instead could short a pin wired to a
// button. The pull resistor is weak (about 45 kOhm).
static inline void pin_off(gpio_dev_t *hw, uint32_t pin) {
  gpio_ll_output_disable(hw, pin);
  // Also detach the PWM, which can enable the output by itself
  esp_rom_gpio_connect_out_signal(pin, SIG_GPIO_OUT_IDX, false, false);
  gpio_ll_pullup_dis(hw, pin);
  gpio_ll_pulldown_en(hw, pin);
  gpio_ll_func_sel(hw, pin, PIN_FUNC_GPIO);
}
