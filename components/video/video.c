// Camera and WiFi, next to Klipper
//
// This file may be distributed under the terms of the GNU GPLv3 license.

#include "esp_log.h"
#include "esp_ota_ops.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "private.h"
#include "video.h"

static const char *TAG = "video";

// After an update over WiFi, the bootloader goes back to the previous firmware
// at the next restart, unless the new one has proved that it can be updated too
static void confirm_firmware(void)
{
    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &state)
        || state != ESP_OTA_IMG_PENDING_VERIFY)
        return;
    ESP_LOGW(TAG, "New firmware: waiting for the WiFi to keep it");
    struct network_status net;
    do {
        vTaskDelay(pdMS_TO_TICKS(500));
        network_get_status(&net);
    } while (!net.connected);
    esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    ESP_LOGW(TAG, "New firmware kept: %s", esp_err_to_name(err));
}

static void video_task(void *arg)
{
    // Never use ESP_ERROR_CHECK() here: it restarts the board, and Klipper
    // with it
    esp_err_t err = settings_init();
    if (err)
        ESP_LOGE(TAG, "Settings: %s", esp_err_to_name(err));
    camera_start();
    err = network_start();
    if (err)
        ESP_LOGE(TAG, "WiFi: %s", esp_err_to_name(err));
    else if ((err = web_start(arg)))
        ESP_LOGE(TAG, "Web server: %s", esp_err_to_name(err));
    else
        confirm_firmware();
    vTaskDelete(NULL);
}

void video_start(bool (*is_klipper_connected)(void))
{
    if (xTaskCreatePinnedToCore(video_task, "video", 6144, is_klipper_connected, 5,
                                NULL, VIDEO_CORE) != pdPASS)
        ESP_LOGE(TAG, "Not enough memory");
}
