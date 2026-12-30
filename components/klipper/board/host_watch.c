// Stop the outputs when the host goes silent, and recover when it is back
//
// Without this, an output keeps its last value for as long as Klipper is gone.
//
// This file may be distributed under the terms of the GNU GPLv3 license.

#include "board/misc.h" // timer_read_time
#include "command.h"    // shutdown
#include "esp_system.h" // esp_restart
#include "internal.h"   // host_is_connected
#include "sched.h"      // DECL_TASK

// Klipper queries the clock of each board about once per second, but its main
// loop can pause for more than 2 seconds when a print starts or ends.
#define HOST_TIMEOUT_US 10000000

static uint32_t last_message_time;
static uint8_t is_configured, is_host_lost;
static volatile uint8_t is_connected;

// Klipper sent a message less than 10 seconds ago. Any task may ask.
_Bool host_is_connected(void)
{
    return is_connected;
}

// The linker redirects the calls of these two Klipper functions to the
// __wrap_ versions below (see CMakeLists.txt).

void __real_command_finalize_config(uint32_t *args);
void __wrap_command_finalize_config(uint32_t *args)
{
    __real_command_finalize_config(args);
    is_configured = 1;
}

// Called for each valid message block
void __real_command_dispatch(uint8_t *buf, uint_fast8_t msglen);
void __wrap_command_dispatch(uint8_t *buf, uint_fast8_t msglen)
{
    if (is_host_lost)
        // Klipper refuses a board that is in shutdown. Start again so that it
        // can configure this one; it repeats the message until it is answered.
        esp_restart();
    last_message_time = timer_read_time();
    is_connected = 1;
    __real_command_dispatch(buf, msglen);
}

// This runs at least every 100ms (see periodic_event() in sched.c)
void host_watch_task(void)
{
    if (!is_connected || timer_read_time() - last_message_time
                         < timer_from_us(HOST_TIMEOUT_US))
        return;
    is_connected = 0;
    // A board stopped for another reason must stay so until the user acts
    if (!is_configured || sched_is_shutdown())
        return;
    is_host_lost = 1;
    shutdown("No message from the host for 10 seconds");
}
DECL_TASK(host_watch_task);
