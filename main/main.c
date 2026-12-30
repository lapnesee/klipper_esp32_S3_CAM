
#include <string.h>
#include "board/gpio.h" // gpio_outputs_off
#include "misc.h" // console_sendf
#include "command.h" // DECL_CONSTANT
#include "internal.h" // console_setup
#include "sched.h" // sched_main
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_system.h" // esp_register_shutdown_handler
#include "esp_task_wdt.h"
#include "video.h"

DECL_CONSTANT_STR("MCU", "esp32");


void command_config_reset(uint32_t *args)
{
    if (! sched_is_shutdown())
        shutdown("config_reset only available when shutdown");
    esp_restart();
}
DECL_COMMAND_FLAGS(command_config_reset, HF_IN_SHUTDOWN, "config_reset");

void main_task(void *pvparameters)
{
    // Subscribe this task to the watchdog timer (5 second timeout).
    // irq_wait() feeds it when idle and watchdog_task() when the board is
    // busy. A blocked task restarts the board (CONFIG_ESP_TASK_WDT_PANIC).
    esp_task_wdt_add(NULL);

    console_setup(NULL);
    sched_main();

    // sched_main() only returns on unrecoverable error
    vTaskDelete(NULL);
}

void app_main(void)
{
    // Everything is off until the host configures the board, and also as soon
    // as it restarts
    gpio_outputs_off();
    ESP_ERROR_CHECK(esp_register_shutdown_handler(gpio_outputs_off));

    // Klipper has core 0 for itself, above everything that ESP-IDF runs there.
    // 16KB stack: Klipper's scheduler + command dispatch need headroom
    xTaskCreatePinnedToCore(main_task, "main_task", 16384, NULL,
                            configMAX_PRIORITIES - 2, NULL, 0);

#ifdef CONFIG_KLIPPER_VIDEO
    video_start(host_is_connected);
#endif
}
