// GPIO functions on esp32
//
// Copyright (C) 2024  Nikhil Robinson <nikhil@techprogeny.com>
//
// This file may be distributed under the terms of the GNU GPLv3 license.

// Unless required by applicable law or agreed to in writing, this
// software is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR
// CONDITIONS OF ANY KIND, either express or implied.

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

/****************************************************************
 * Pin mappings
 ****************************************************************/

DECL_ENUMERATION_RANGE("pin", "GPIO_NUM_0", 0, GPIO_NUM_MAX-1);

gpio_dev_t *hw = &GPIO;

/****************************************************************
 * General Purpose Input Output (GPIO) pins
 ****************************************************************/

static struct gpio_line gpio_lines[GPIO_NUM_MAX];

// Refuse the pins that would cut the flash memory or the link to the host
void gpio_check_pin(uint32_t pin) {
  if (pin >= GPIO_NUM_MAX || !GPIO_IS_VALID_GPIO(pin)) {
    shutdown("Invalid GPIO pin");
  }
#ifdef CONFIG_KLIPPER_CONSOLE_USB_CDC
  if (pin == USB_INT_PHY0_DM_GPIO_NUM || pin == USB_INT_PHY0_DP_GPIO_NUM) {
    shutdown("GPIO pin used by USB");
  }
#endif
  if (esp_gpio_is_reserved(BIT64(pin))) {
    shutdown("GPIO pin already in use");
  }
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
