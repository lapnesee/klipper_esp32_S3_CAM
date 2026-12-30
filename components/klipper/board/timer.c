// ESP32 timer support - robust implementation based on Linux reference
//
// Copyright (C) 2024  Nikhil Robinson <nikhil@techprogeny.com>
//
// This file may be distributed under the terms of the GNU GPLv3 license.

#include "autoconf.h"        // CONFIG_CLOCK_FREQ  
#include "board/irq.h"       // irq_disable
#include "board/misc.h"      // timer_read_time
#include "board/timer_irq.h" // timer_dispatch_many_polling
#include "board/internal.h"  // console_check_event
#include "driver/gptimer.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "sched.h" // DECL_INIT
#include <stdbool.h>
#include <stdio.h>

// Timer resolution: 1MHz = 1µs per tick
#define TIMER_FREQ 1000000

// Default clock frequency if not defined in config
#ifndef CONFIG_CLOCK_FREQ
#define CONFIG_CLOCK_FREQ TIMER_FREQ
#endif

static const char* TAG = "timer";

static gptimer_handle_t gptimer = NULL;
static TaskHandle_t klipper_task = NULL;

// Time of the next software timer (only used from the Klipper task)
static uint32_t next_wake_time;

// Return the current time (in absolute clock ticks).
// The hardware counter is 64-bit; we return the lower 32 bits which
// wrap every ~71 minutes.  timer_is_before() handles the wrap correctly.
uint32_t timer_read_time(void) {
    uint64_t count;
    gptimer_get_raw_count(gptimer, &count);
    return (uint32_t)count;
}

// Return true if the next software timer has to run now.  This compares times
// instead of relying on the alarm interrupt, so an alarm that was programmed
// too late, or that belongs to a replaced timer, can not cause a mistake.
static bool timer_pending(void) {
    return !timer_is_before(timer_read_time(), next_wake_time);
}

// Set timer for next interrupt.  The alarm only ends the sleep of irq_wait().
void timer_set(uint32_t next) {
    next_wake_time = next;

    // Map the 32-bit Klipper time to the 64-bit hardware counter
    uint64_t hw;
    gptimer_get_raw_count(gptimer, &hw);
    int32_t diff = next - (uint32_t)hw;
    if (diff <= 0)
        // Already due - timer_pending() reports it before the next sleep
        return;

    gptimer_alarm_config_t alarm_config = {
        .alarm_count = hw + diff,
        .reload_count = 0,
        .flags.auto_reload_on_alarm = false
    };
    gptimer_set_alarm_action(gptimer, &alarm_config);
}

// Activate timer dispatch as soon as possible
void timer_kick(void) { 
    uint32_t now = timer_read_time();
    timer_set(now + timer_from_us(50)); // 50µs from now
}

/****************************************************************
 * Setup and irqs
 ****************************************************************/

// Wake the Klipper task if it sleeps in irq_wait() (called from interrupts)
void IRAM_ATTR irq_wake_from_isr(BaseType_t *task_woken) {
    if (klipper_task)
        vTaskNotifyGiveFromISR(klipper_task, task_woken);
}

static bool IRAM_ATTR timer_irq_handler(
    gptimer_handle_t timer, const gptimer_alarm_event_data_t *edata,
    void *user_data) {

    // Do NOT call gptimer_stop() here: stopping the timer freezes the hardware
    // counter, making timer_read_time() return stale values.  With
    // auto_reload_on_alarm=false the alarm fires once and will not re-trigger
    // on its own.
    BaseType_t high_task_awoken = pdFALSE;
    irq_wake_from_isr(&high_task_awoken);
    return (high_task_awoken == pdTRUE);
}

void timer_init(void) {
    ESP_LOGI(TAG, "Initializing timer with frequency %d Hz", CONFIG_CLOCK_FREQ);

    // Capture the handle of the task that calls timer_init() (the Klipper main
    // task) so the ISR can send it a direct-to-task notification.
    klipper_task = xTaskGetCurrentTaskHandle();

    gptimer_config_t timer_config = {
        .clk_src = GPTIMER_CLK_SRC_DEFAULT,
        .direction = GPTIMER_COUNT_UP,
        .resolution_hz = TIMER_FREQ, // 1MHz, 1 tick=1µs
    };
    ESP_ERROR_CHECK(gptimer_new_timer(&timer_config, &gptimer));

    gptimer_event_callbacks_t cbs = {
        .on_alarm = timer_irq_handler,
    };
    ESP_ERROR_CHECK(gptimer_register_event_callbacks(gptimer, &cbs, NULL));

    ESP_ERROR_CHECK(gptimer_enable(gptimer));

    // Start the counter running once; alarm target is updated via timer_set()
    // without ever stopping/starting the timer again.
    timer_kick();
    ESP_ERROR_CHECK(gptimer_start(gptimer));
    
    ESP_LOGI(TAG, "Timer initialized successfully");
}
DECL_INIT(timer_init);

// Run the software timers that are due
static void timer_dispatch(void) {
    timer_set(timer_dispatch_many_polling());
}

// Called by timer_dispatch_many_polling() while it waits for a close timer
void timer_dispatch_irq_poll(void) {
}

// Called by timer_dispatch_many_polling() when timers use a lot of time: let
// it know that tasks have work to do
void timer_dispatch_task_poll(void) {
    if (console_check_event())
        sched_wake_tasks();
}

/****************************************************************
 * Interrupt wrappers - ESP32 specific implementations
 ****************************************************************/

// All Klipper code, timers included, runs in the Klipper task: the interrupt
// handlers of this port only set a flag and wake that task.  There is thus
// nothing to protect here, as in the other Klipper ports that poll their
// timers.  A FreeRTOS lock would even be harmful: it counts its owners, while
// shutdown() leaves a protected section with longjmp() and never releases it.
void irq_disable(void) {
    barrier();
}

void irq_enable(void) {
    barrier();
}

irqstatus_t irq_save(void) {
    barrier();
    return 0;
}

void irq_restore(irqstatus_t flag) {
    barrier();
}

// Called in a loop by run_tasks() until a task has to run
void irq_wait(void) {
    esp_task_wdt_reset();

    if (timer_pending()) {
        timer_dispatch();
        return;
    }
    if (console_check_event()) {
        sched_wake_tasks();
        return;
    }

    // Sleep until an interrupt calls irq_wake_from_isr().  A notification sent
    // since the checks above is kept, so it can not be missed.
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(5));
}

void irq_poll(void) {
    if (timer_pending())
        timer_dispatch();
}

// Feed the task watchdog when the board is too busy to call irq_wait()
void watchdog_task(void) {
    esp_task_wdt_reset();
}
DECL_TASK(watchdog_task);
