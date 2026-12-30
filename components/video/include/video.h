#pragma once

#include <stdbool.h>

// Start the camera, the WiFi and the web server on core 1. Returns at once. A
// failure only disables the video: it is reported by /status. The callback tells
// if Klipper uses the board, which must not restart then.
void video_start(bool (*is_klipper_connected)(void));
