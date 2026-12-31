#pragma once
// Shared by the files of this component

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

// Klipper runs on core 0
#define VIDEO_CORE 1

/****************************************************************
 * settings.c
 ****************************************************************/

struct settings {
    char wifi_ssid[33], wifi_password[65];
    // Camera
    uint8_t size;      // index in camera_sizes
    uint8_t quality;   // 4 (best) to 40
    uint8_t rotate;    // quarter turns to the right
    int8_t brightness; // -2 to 2
    // Kept apart in flash, see settings.c: add new settings below
    bool adapt;        // compress more when the WiFi is slow
};

esp_err_t settings_init(void);
void settings_get(struct settings *s);
esp_err_t settings_save(const struct settings *s);
// Forget the WiFi and the administration password, keep the camera settings
esp_err_t settings_forget_wifi(void);
esp_err_t settings_set_admin(const char *password);
bool settings_check_admin(const char *password);
// Password of the setup network, chosen by the board once and for all
#define SETUP_PASSWORD_LENGTH 10
esp_err_t settings_get_setup_password(char password[SETUP_PASSWORD_LENGTH + 1]);

/****************************************************************
 * camera.c
 ****************************************************************/

struct frame {
    int refs;
    uint32_t number;
    size_t len;
    uint8_t data[];
};

struct camera_size {
    const char *name;
    int framesize;
};
extern const struct camera_size camera_sizes[];
extern const int camera_size_count;

struct camera_status {
    const char *sensor; // NULL if there is no camera
    const char *error;  // NULL if all is well
    float fps;
    uint32_t frames, dropped;
    int quality; // in use now, see camera_report_send()
};

void camera_start(void);
// Take the settings into account
void camera_update(void);
// Wait for a frame newer than the given number, NULL if there is none in time.
// The camera only works while this function is called.
struct frame *camera_get_frame(uint32_t after, int timeout_ms);
void camera_release_frame(struct frame *f);
uint32_t camera_last_number(void);
// Time a viewer needed to send a frame. When it is too long for all of them,
// the frames are compressed more than the settings ask, if they allow it.
void camera_report_send(int64_t us);
void camera_get_status(struct camera_status *st);

/****************************************************************
 * network.c
 ****************************************************************/

struct network_status {
    bool setup;     // the board shows its own setup network
    bool connected; // to the WiFi of the settings
    int rssi;
    char ip[16];
};

esp_err_t network_start(void);
// Use the WiFi of the settings, or the setup network if there is none
void network_update(void);
void network_get_status(struct network_status *st);

/****************************************************************
 * web.c
 ****************************************************************/

// The callback tells if Klipper uses the board
esp_err_t web_start(bool (*is_klipper_connected)(void));
