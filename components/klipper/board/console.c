// ESP32 Console - direct driver implementation (no VFS/stdin/stdout)
// Uses usb_serial_jtag_read/write_bytes() or uart_read/write_bytes() directly
// so that Klipper's binary framing is never mangled by line-ending translation.
//
// Copyright (C) 2024  Nikhil Robinson <nikhil@techprogeny.com>
// Based on Klipper Linux console.c by Kevin O'Connor <kevin@koconnor.net>
//
// This file may be distributed under the terms of the GNU GPLv3 license.

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "autoconf.h"

#ifdef CONFIG_KLIPPER_CONSOLE_UART
#include "driver/uart.h"
#include "driver/uart_select.h"
#endif

#ifdef CONFIG_KLIPPER_CONSOLE_USB_CDC
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_select.h"
#endif

#include "esp_log.h"

#include "board/irq.h"
#include "board/misc.h"
#include "command.h"
#include "board/internal.h"
#include "board/serial_irq.h"
#include "sched.h"

#ifndef CONFIG_KLIPPER_CONSOLE_RX_BUFFER_SIZE
#define CONFIG_KLIPPER_CONSOLE_RX_BUFFER_SIZE 4096
#endif
#ifndef CONFIG_KLIPPER_UART_TX_BUFFER_SIZE
#define CONFIG_KLIPPER_UART_TX_BUFFER_SIZE 256
#endif

static const char *TAG = "console";

static volatile uint8_t console_active = 0;
static volatile uint8_t tx_pending = 0;

// Set by the driver interrupt when bytes arrived or transmit space was freed
static volatile uint8_t console_event = 0;

// Stubs required by internal.h / Linux-compat layer
void report_errno(char *where, int rc) { (void)where; (void)rc; }
int  set_non_blocking(int fd)          { (void)fd; return 0; }
int  set_close_on_exec(int fd)         { (void)fd; return 0; }

/****************************************************************
 * Driver notifications
 ****************************************************************/

// Return true if console_io_task() has something to do
int console_check_event(void)
{
    return console_event;
}

#ifdef CONFIG_KLIPPER_CONSOLE_USB_CDC
static void IRAM_ATTR console_notify(usj_select_notif_t notif,
                                     BaseType_t *task_woken)
{
    console_event = 1;
    irq_wake_from_isr(task_woken);
}
#elif defined(CONFIG_KLIPPER_CONSOLE_UART)
static void IRAM_ATTR console_notify(uart_port_t uart_num,
                                     uart_select_notif_t notif,
                                     BaseType_t *task_woken)
{
    console_event = 1;
    irq_wake_from_isr(task_woken);
}
#endif

/****************************************************************
 * Low-level read / write wrappers (these never block)
 ****************************************************************/

static int console_read(uint8_t *buf, int maxlen)
{
#ifdef CONFIG_KLIPPER_CONSOLE_USB_CDC
    return usb_serial_jtag_read_bytes(buf, maxlen, 0);
#elif defined(CONFIG_KLIPPER_CONSOLE_UART)
    return uart_read_bytes(CONFIG_KLIPPER_UART_NUM, buf, maxlen, 0);
#else
    return 0;
#endif
}

// Queue a block of bytes. Returns 0 if there is not enough room for all of it.
static int console_write(const uint8_t *buf, int len)
{
#ifdef CONFIG_KLIPPER_CONSOLE_USB_CDC
    return usb_serial_jtag_write_bytes(buf, len, 0) == len;
#elif defined(CONFIG_KLIPPER_CONSOLE_UART)
    size_t avail = 0;
    uart_get_tx_buffer_free_size(CONFIG_KLIPPER_UART_NUM, &avail);
    if (avail < len)
        return 0;
    return uart_write_bytes(CONFIG_KLIPPER_UART_NUM, buf, len) == len;
#else
    return 1;
#endif
}

/****************************************************************
 * Setup
 ****************************************************************/

int console_setup(char *name)
{
    (void)name;
    if (console_active)
        // main_task() and DECL_INIT() both call this function
        return 0;

#ifdef CONFIG_KLIPPER_CONSOLE_USB_CDC
    ESP_LOGI(TAG, "Setting up USB CDC console (direct driver)");
    usb_serial_jtag_driver_config_t cfg = {
        .rx_buffer_size = CONFIG_KLIPPER_CONSOLE_RX_BUFFER_SIZE,
        .tx_buffer_size = CONFIG_KLIPPER_UART_TX_BUFFER_SIZE,
    };
    esp_err_t err = usb_serial_jtag_driver_install(&cfg);
    if (err == ESP_ERR_INVALID_STATE) {
        // Driver already installed by ESP-IDF console (CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG_ENABLED)
        ESP_LOGW(TAG, "USB JTAG driver already installed, reusing it");
    } else if (err != ESP_OK) {
        ESP_LOGE(TAG, "usb_serial_jtag_driver_install: %s",
                 esp_err_to_name(err));
        return -1;
    }
    usb_serial_jtag_set_select_notif_callback(console_notify);

#elif defined(CONFIG_KLIPPER_CONSOLE_UART)
    ESP_LOGI(TAG, "Setting up UART console on UART%d baud %d",
             CONFIG_KLIPPER_UART_NUM, CONFIG_KLIPPER_UART_BAUD_RATE);
    uart_config_t uart_cfg = {
        .baud_rate  = CONFIG_KLIPPER_UART_BAUD_RATE,
        .data_bits  = UART_DATA_8_BITS,
        .parity     = UART_PARITY_DISABLE,
        .stop_bits  = UART_STOP_BITS_1,
        .flow_ctrl  = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_APB,
    };
    esp_err_t err = uart_driver_install(CONFIG_KLIPPER_UART_NUM,
                                        CONFIG_KLIPPER_CONSOLE_RX_BUFFER_SIZE,
                                        CONFIG_KLIPPER_UART_TX_BUFFER_SIZE,
                                        0, NULL, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "uart_driver_install: %s", esp_err_to_name(err));
        return -1;
    }
    uart_param_config(CONFIG_KLIPPER_UART_NUM, &uart_cfg);
    uart_set_pin(CONFIG_KLIPPER_UART_NUM,
                 CONFIG_KLIPPER_UART_TX_PIN, CONFIG_KLIPPER_UART_RX_PIN,
                 CONFIG_KLIPPER_UART_RTS_PIN, CONFIG_KLIPPER_UART_CTS_PIN);
    uart_set_select_notif_callback(CONFIG_KLIPPER_UART_NUM, console_notify);

#else
    ESP_LOGE(TAG, "No console interface configured");
    return -1;
#endif

    console_active = 1;
    tx_pending = 0;
    ESP_LOGI(TAG, "Console ready");
    return 0;
}

void
console_init(void)
{
    console_setup("serial");
}
DECL_INIT(console_init);

/****************************************************************
 * Console I/O task (board layer)
 ****************************************************************/

void serial_enable_tx_irq(void)
{
    tx_pending = 1;
    sched_wake_tasks();  // ensure console_io_task runs promptly to drain TX
}

void console_io_task(void)
{
    if (!console_active)
        return;

    // Clear the event first: one that comes later causes another run
    console_event = 0;

    // RX: feed each byte into serial_irq framing.  The USB driver stops a read
    // at the end of its ring buffer: read twice to also get what follows, or it
    // would wait for the next event (up to 100ms).
    uint8_t rxbuf[CONFIG_KLIPPER_CONSOLE_RX_BUFFER_SIZE];
    for (int pass = 0; pass < 2; pass++) {
        int n = console_read(rxbuf, sizeof(rxbuf));
        for (int i = 0; i < n; i++)
            serial_rx_byte(rxbuf[i]);
    }

    // TX: drain bytes queued by serial_irq.c.  A block that does not fit in the
    // driver buffer is kept: the driver signals an event when it frees space.
    static uint8_t txbuf[MESSAGE_MAX];
    static int txlen;
    if (tx_pending) {
        uint8_t b;
        if (!txlen)
            while (txlen < (int)sizeof(txbuf) && serial_get_tx_byte(&b) >= 0)
                txbuf[txlen++] = b;
        if (!txlen) {
            tx_pending = 0;
        } else if (console_write(txbuf, txlen)) {
            txlen = 0;
            // Run again to send the rest, if any
            sched_wake_tasks();
        }
    }
}
DECL_TASK(console_io_task);

void console_shutdown(void)
{
    // Keep console_active = 1 so that I/O continues during shutdown.
    // Klipper's host needs serial to remain functional to send recovery
    // commands (e.g. config_reset).  Only TX draining and RX polling are
    // performed here; the scheduler already blocks non-shutdown commands.
}
DECL_SHUTDOWN(console_shutdown);
