// GPIO functions on esp32
//
// Copyright (C) 2024  Nikhil Robinson <nikhil@techprogeny.com>
//
// This file may be distributed under the terms of the GNU GPLv3 license.

// Unless required by applicable law or agreed to in writing, this
// software is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR
// CONDITIONS OF ANY KIND, either express or implied.

#include "board_pins.h" // pin_off
#include "gpio.h" // gpio_out_setup
#include "irq.h"  // irq_save
#include "command.h"    // shutdown
#include "esp_private/esp_gpio_reserve.h" // esp_gpio_is_reserved
#include "esp_rom_gpio.h" // esp_rom_gpio_connect_out_signal
#include "hal/gpio_ll.h"
#include "sched.h" // sched_shutdown
#include "soc/gpio_num.h"
#include "soc/gpio_struct.h"
#include "soc/gpio_sig_map.h" // SIG_GPIO_OUT_IDX
#include "soc/io_mux_reg.h" // PIN_FUNC_GPIO
#include <stdbool.h>

/****************************************************************
 * Pin mappings
 ****************************************************************/

DECL_ENUMERATION_RANGE("pin", "GPIO_NUM_0", 0, GPIO_NUM_MAX);

gpio_dev_t *hw = &GPIO;

/****************************************************************
 * General Purpose Input Output (GPIO) pins
 ****************************************************************/

static struct gpio_line gpio_lines[GPIO_NUM_MAX];

// Return true if the pin carries the link to the host
static bool is_usb_pin(uint32_t pin) {
#ifdef CONFIG_KLIPPER_CONSOLE_USB_CDC
  return pin == USB_INT_PHY0_DM_GPIO_NUM || pin == USB_INT_PHY0_DP_GPIO_NUM;
#else
  return false;
#endif
}

// Refuse the pins that the board needs for something else
void gpio_check_pin(uint32_t pin) {
  if (pin >= GPIO_NUM_MAX || !GPIO_IS_VALID_GPIO(pin)) {
    shutdown("Invalid GPIO pin");
  }
  if (is_usb_pin(pin)) {
    shutdown("GPIO pin used by USB");
  }
  if (CAMERA_PINS & BIT64(pin)) {
    shutdown("GPIO pin used by the camera");
  }
  if (BOARD_PINS & BIT64(pin)) {
    shutdown("GPIO pin reserved by the board");
  }
  if (esp_gpio_is_reserved(BIT64(pin))) {
    shutdown("GPIO pin already in use");
  }
}

// Turn off all outputs until the host asks for something else. A restart of the
// software does not reset the pins: they would keep driving their last level.
void gpio_outputs_off(void) {
  // Choose the pins on the first call, at startup: only the memories have
  // reserved theirs by then. The PWM driver also reserves the pins it uses.
  static uint64_t pins;
  if (!pins) {
    for (uint32_t pin = 0; pin < GPIO_NUM_MAX; pin++) {
      if (GPIO_IS_VALID_OUTPUT_GPIO(pin) && !is_usb_pin(pin)
          && !((CAMERA_PINS | BOARD_PINS) & BIT64(pin))
          && !esp_gpio_is_reserved(BIT64(pin))) {
        pins |= BIT64(pin);
      }
    }
  }
  for (uint32_t pin = 0; pin < GPIO_NUM_MAX; pin++) {
    if (pins & BIT64(pin)) {
      pin_off(hw, pin);
    }
  }
}

// Turn off all outputs as soon as the firmware crashes, before the ESP-IDF
// prints its report
void __real_esp_panic_handler(void *info);
void __wrap_esp_panic_handler(void *info) {
  gpio_outputs_off();
  __real_esp_panic_handler(info);
}

struct gpio_out gpio_out_setup(uint32_t gpio_num, uint32_t val) {
  gpio_check_pin(gpio_num);

  struct gpio_line *line = &gpio_lines[gpio_num];
  line->pin = gpio_num;
  line->state = !!val;
  struct gpio_out g = {.line = line};
  // Set the level first, so that the pin does not glitch
  gpio_out_write(g, val);
  // Pins do not all start as GPIO (39 to 42 are JTAG pins, for example)
  esp_rom_gpio_connect_out_signal(gpio_num, SIG_GPIO_OUT_IDX, false, false);
  gpio_ll_func_sel(hw, gpio_num, PIN_FUNC_GPIO);
  gpio_ll_output_enable(hw, gpio_num);
  return g;
}

void gpio_out_reset(struct gpio_out g, uint32_t val) {
  gpio_out_setup(g.line->pin, val);
}

void gpio_out_toggle_noirq(struct gpio_out g) {
  gpio_ll_set_level(hw, g.line->pin, !g.line->state);
  g.line->state ^= 1;
}

void gpio_out_toggle(struct gpio_out g) {
  irqstatus_t flag = irq_save();
  gpio_out_toggle_noirq(g);
  irq_restore(flag);
}

void gpio_out_write(struct gpio_out g, uint32_t val) {
  irqstatus_t flag = irq_save();
  gpio_ll_set_level(hw, g.line->pin, val);
  g.line->state = !!val;
  irq_restore(flag);
}

struct gpio_in gpio_in_setup(uint8_t pin, int8_t pull_up) {
  gpio_check_pin(pin);

  struct gpio_in g = {.pin = pin};
  gpio_ll_output_disable(hw, pin);
  gpio_ll_func_sel(hw, pin, PIN_FUNC_GPIO);
  gpio_ll_input_enable(hw, pin);
  if (pull_up > 0) {
    gpio_ll_pullup_en(hw, pin);
    gpio_ll_pulldown_dis(hw, pin);
  } else if (pull_up < 0) {
    gpio_ll_pullup_dis(hw, pin);
    gpio_ll_pulldown_en(hw, pin);
  } else {
    gpio_ll_pullup_dis(hw, pin);
    gpio_ll_pulldown_dis(hw, pin);
  }

  return g;
}

void gpio_in_reset(struct gpio_in g, int8_t pull_up) {
  gpio_in_setup(g.pin, pull_up);
}

uint8_t gpio_in_read(struct gpio_in g) { return gpio_ll_get_level(hw, g.pin); }
