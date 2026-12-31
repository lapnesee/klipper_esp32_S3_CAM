// One capture shared by all the viewers
//
// The camera task copies each picture to the PSRAM and the viewers share this
// copy. A slow viewer keeps an old copy while the others go on.
//
// The signals of the camera disturb the WiFi of the board: about half of the weak
// frames were lost, measured with an OV5640. So they are as weak as possible,
// and the camera is off when nobody watches.
//
// This file may be distributed under the terms of the GNU GPLv3 license.

#include <errno.h>
#include <pthread.h>
#include <string.h>
#include <time.h>
#include "driver/gpio.h"
#include "esp_camera.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "private.h"

static const char *TAG = "camera";

// The camera stops this long after the last request for a frame
#define IDLE_US 10000000
#define RETRY_US 5000000
#define BUFFERS 2
#define PIN_XCLK 15
// The first pictures are too dark or too bright
#define SKIPPED_FRAMES 4

// Over a weak WiFi, smaller frames are the only way to send more of them. Above
// this value they hardly get smaller: 22 kB at least in 1280x720.
#define WEAKEST_QUALITY 30
#define SLOW_SEND_US 60000
// Far enough from SLOW_SEND_US: a frame can be 1.5 times bigger after the change
#define FAST_SEND_US 30000
#define ADAPT_US 1000000
#define FORGET_US 5000000

const struct camera_size camera_sizes[] = {
    {"640x480", FRAMESIZE_VGA},
    {"800x600", FRAMESIZE_SVGA},
    {"1280x720", FRAMESIZE_HD},
    {"1920x1080", FRAMESIZE_FHD},
};
const int camera_size_count = sizeof(camera_sizes) / sizeof(camera_sizes[0]);

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
// All these are protected by the lock
static struct frame *latest;
static uint32_t last_number, dropped;
static int64_t wanted_until;
static bool need_update;
static const char *sensor_name, *error = "Camera not started";
static int64_t frame_times[16];
static int64_t fastest_send; // since the last change, zero if none
static int quality;

/****************************************************************
 * Frames
 ****************************************************************/

static void release_locked(struct frame *f)
{
    if (f && !--f->refs)
        heap_caps_free(f);
}

void camera_release_frame(struct frame *f)
{
    pthread_mutex_lock(&lock);
    release_locked(f);
    pthread_mutex_unlock(&lock);
}

struct frame *camera_get_frame(uint32_t after, int timeout_ms)
{
    // The clock of pthread_cond_timedwait(). Nothing sets it on this board.
    struct timespec end;
    clock_gettime(CLOCK_REALTIME, &end);
    end.tv_sec += timeout_ms / 1000;
    end.tv_nsec += (timeout_ms % 1000) * 1000000L;
    if (end.tv_nsec >= 1000000000L) {
        end.tv_nsec -= 1000000000L;
        end.tv_sec++;
    }

    struct frame *f = NULL;
    pthread_mutex_lock(&lock);
    wanted_until = esp_timer_get_time() + timeout_ms * 1000LL + IDLE_US;
    pthread_cond_broadcast(&changed);
    while (!latest || (int32_t)(latest->number - after) <= 0)
        if (pthread_cond_timedwait(&changed, &lock, &end) == ETIMEDOUT)
            goto out;
    f = latest;
    f->refs++;
out:
    wanted_until = esp_timer_get_time() + IDLE_US;
    pthread_mutex_unlock(&lock);
    return f;
}

uint32_t camera_last_number(void)
{
    pthread_mutex_lock(&lock);
    uint32_t number = last_number;
    pthread_mutex_unlock(&lock);
    return number;
}

void camera_report_send(int64_t us)
{
    pthread_mutex_lock(&lock);
    // One slow viewer must not spoil the picture of the others
    if (!fastest_send || us < fastest_send)
        fastest_send = us;
    pthread_mutex_unlock(&lock);
}

// The sensor only turns by 180 degrees. For a quarter turn, each picture says
// how to show it: browsers obey this EXIF tag, and it costs nothing.
static const uint8_t exif[] = {
    0xff, 0xe1, 0, 34, 'E', 'x', 'i', 'f', 0, 0,
    'M', 'M', 0, 42, 0, 0, 0, 8,       // big endian, first list at 8
    0, 1,                              // one entry:
    0x01, 0x12, 0, 3, 0, 0, 0, 1, 0, 0 /* orientation */, 0, 0,
    0, 0, 0, 0,                        // no other list
};
#define EXIF_ORIENTATION 29

static void publish(const camera_fb_t *fb)
{
    struct settings s;
    settings_get(&s);
    size_t extra = s.rotate % 2 && fb->len > 2 ? sizeof(exif) : 0;
    struct frame *f = heap_caps_malloc(sizeof(*f) + extra + fb->len,
                                       MALLOC_CAP_SPIRAM);
    if (f) {
        f->refs = 1;
        f->len = extra + fb->len;
        memcpy(f->data + extra, fb->buf, fb->len);
        if (extra) {
            // Just after the two bytes that start every JPEG
            memcpy(f->data, fb->buf, 2);
            memcpy(f->data + 2, exif, sizeof(exif));
            f->data[2 + EXIF_ORIENTATION] = s.rotate == 1 ? 6 : 8;
        }
    }
    pthread_mutex_lock(&lock);
    if (f) {
        f->number = ++last_number;
        frame_times[f->number % 16] = esp_timer_get_time();
        release_locked(latest);
        latest = f;
        error = NULL;
        pthread_cond_broadcast(&changed);
    } else {
        dropped++;
        error = "Not enough memory";
    }
    pthread_mutex_unlock(&lock);
}

void camera_get_status(struct camera_status *st)
{
    pthread_mutex_lock(&lock);
    st->sensor = sensor_name;
    st->error = error;
    st->frames = last_number;
    st->dropped = dropped;
    st->quality = quality;
    // Rate of the last 16 frames, zero when the camera is idle
    int64_t last = frame_times[last_number % 16];
    int64_t first = frame_times[(last_number + 1) % 16];
    st->fps = 0;
    if (first && esp_timer_get_time() - last < 1000000)
        st->fps = 15 * 1e6 / (last - first);
    pthread_mutex_unlock(&lock);
}

/****************************************************************
 * Camera task
 ****************************************************************/

static void set_error(const char *text)
{
    pthread_mutex_lock(&lock);
    error = text;
    pthread_mutex_unlock(&lock);
}

static bool open_camera(void)
{
    struct settings s;
    settings_get(&s);
    if (s.size >= camera_size_count)
        s.size = 0;
    // Wiring of CAMERA_MODEL_ESP32S3_EYE, refused to Klipper by board_pins.h
    camera_config_t config = {
        .pin_pwdn = -1, .pin_reset = -1, .pin_xclk = PIN_XCLK,
        .pin_sccb_sda = 4, .pin_sccb_scl = 5,
        .pin_d7 = 16, .pin_d6 = 17, .pin_d5 = 18, .pin_d4 = 12,
        .pin_d3 = 10, .pin_d2 = 8, .pin_d1 = 9, .pin_d0 = 11,
        .pin_vsync = 6, .pin_href = 7, .pin_pclk = 13,
        .xclk_freq_hz = 20000000,
        .pixel_format = PIXFORMAT_JPEG,
        .frame_size = camera_sizes[s.size].framesize,
        .jpeg_quality = s.quality,
        .fb_count = BUFFERS,
        .fb_location = CAMERA_FB_IN_PSRAM,
        .grab_mode = CAMERA_GRAB_WHEN_EMPTY,
    };
    esp_err_t err = esp_camera_init(&config);
    if (err) {
        ESP_LOGE(TAG, "No camera: %s", esp_err_to_name(err));
        set_error("Camera not found");
        return false;
    }
    sensor_t *sensor = esp_camera_sensor_get();
    camera_sensor_info_t *info = esp_camera_sensor_get_info(&sensor->id);
    gpio_set_drive_capability(PIN_XCLK, GPIO_DRIVE_CAP_0);
    if (sensor->id.PID == OV5640_PID)
        // Output drive: 1x instead of the 4x of the driver
        sensor->set_reg(sensor, 0x302c, 0xc0, 0x00);
    sensor->set_vflip(sensor, s.rotate == 2);
    sensor->set_hmirror(sensor, s.rotate == 2);
    sensor->set_brightness(sensor, s.brightness);
    pthread_mutex_lock(&lock);
    sensor_name = info ? info->name : "unknown";
    quality = s.quality;
    fastest_send = 0;
    error = NULL;
    pthread_mutex_unlock(&lock);
    ESP_LOGI(TAG, "%s, %s", sensor_name, camera_sizes[s.size].name);
    return true;
}

static void adapt_quality(void)
{
    static int64_t next;
    int64_t now = esp_timer_get_time();
    if (now < next)
        return;
    struct settings s;
    settings_get(&s);
    if (!s.adapt)
        // The camera was opened again with the quality of the settings
        return;
    pthread_mutex_lock(&lock);
    int64_t send = fastest_send;
    int q = quality;
    fastest_send = 0;
    pthread_mutex_unlock(&lock);
    if (!send && now - next < FORGET_US)
        // No frame was sent yet: look again at the next one
        return;
    next = now + ADAPT_US;
    if (send > SLOW_SEND_US && q < WEAKEST_QUALITY)
        q = q + 6 < WEAKEST_QUALITY ? q + 6 : WEAKEST_QUALITY;
    else if (send < FAST_SEND_US && q > s.quality)
        q = q - 3 > s.quality ? q - 3 : s.quality;
    else
        return;
    sensor_t *sensor = esp_camera_sensor_get();
    if (sensor->set_quality(sensor, q))
        return;
    pthread_mutex_lock(&lock);
    quality = q;
    pthread_mutex_unlock(&lock);
}

static void camera_task(void *arg)
{
    // Open it once at startup, to report its absence
    bool is_open = open_camera();
    int skip = 0, failures = 0;
    for (;;) {
        pthread_mutex_lock(&lock);
        bool wanted = esp_timer_get_time() < wanted_until;
        if (!wanted && !is_open) {
            // Sleep until somebody watches
            pthread_cond_wait(&changed, &lock);
            pthread_mutex_unlock(&lock);
            continue;
        }
        bool reopen = !is_open || need_update || failures >= 2;
        need_update = false;
        pthread_mutex_unlock(&lock);

        if (is_open && (!wanted || reopen)) {
            esp_camera_deinit();
            is_open = false;
        }
        if (!wanted)
            continue;
        if (reopen) {
            is_open = open_camera();
            failures = 0;
            skip = SKIPPED_FRAMES;
            if (!is_open) {
                vTaskDelay(pdMS_TO_TICKS(RETRY_US / 1000));
                continue;
            }
        }

        camera_fb_t *fb = esp_camera_fb_get();
        if (!fb) {
            ESP_LOGW(TAG, "No picture");
            set_error("The camera sends no picture");
            failures++;
            continue;
        }
        failures = 0;
        if (skip)
            skip--;
        else
            publish(fb);
        esp_camera_fb_return(fb);
        adapt_quality();
    }
}

void camera_update(void)
{
    pthread_mutex_lock(&lock);
    need_update = true;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&lock);
}

void camera_start(void)
{
    if (xTaskCreatePinnedToCore(camera_task, "camera", 4096, NULL, 6, NULL,
                                VIDEO_CORE) != pdPASS)
        set_error("Not enough memory");
}
