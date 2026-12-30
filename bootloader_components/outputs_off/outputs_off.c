// Turn off the outputs at the very start of the bootloader: the firmware starts
// a few hundred milliseconds later

#include "../../components/klipper/board/board_pins.h" // pin_off
#include "soc/soc_caps.h" // SOC_GPIO_VALID_OUTPUT_GPIO_MASK

// Referenced by the linker, so that it keeps this file
void bootloader_hooks_include(void) {}

void bootloader_before_init(void) {
#ifdef CONFIG_KLIPPER_ESP32S3_CAM_PINS
  uint64_t pins = SOC_GPIO_VALID_OUTPUT_GPIO_MASK & ~(CAMERA_PINS | BOARD_PINS);
  for (uint32_t pin = 0; pin < SOC_GPIO_PIN_COUNT; pin++) {
    if (pins & BIT64(pin)) {
      pin_off(&GPIO, pin);
    }
  }
#endif
}
