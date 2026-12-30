// WiFi: the network of the settings, or a setup network of our own
//
// This file may be distributed under the terms of the GNU GPLv3 license.

#include <stdio.h>
#include <string.h>
#include "driver/gpio.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "private.h"

static const char *TAG = "network";

#define BOOT_BUTTON GPIO_NUM_0
#define BUTTON_POLL_MS 50
#define BUTTON_HOLD_MS 5000
#define RETRY_US 3000000

static esp_netif_t *sta_netif, *ap_netif;
static esp_timer_handle_t retry_timer;
static TaskHandle_t network_task_handle;
static volatile bool is_setup, is_connected;
static char name[16]; // ESPCAM-xxxx

/****************************************************************
 * Events
 ****************************************************************/

// Events arrive on core 0: do as little as possible here
static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        is_connected = true;
        ip_event_got_ip_t *event = data;
        ESP_LOGI(TAG, "Connected: http://" IPSTR "/",
                 IP2STR(&event->ip_info.ip));
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *event = data;
        if (is_connected || !esp_timer_is_active(retry_timer))
            ESP_LOGW(TAG, "Not connected (reason %d)", event->reason);
        is_connected = false;
        if (!is_setup)
            // Try again for ever
            esp_timer_start_once(retry_timer, RETRY_US);
    }
}

static void on_retry(void *arg)
{
    if (!is_setup)
        esp_wifi_connect();
}

/****************************************************************
 * Modes
 ****************************************************************/

static esp_err_t start_setup(void)
{
    wifi_config_t config = {
        .ap = {
            .max_connection = 4,
            .authmode = WIFI_AUTH_WPA2_PSK,
            .channel = 6,
        },
    };
    strcpy((char *)config.ap.ssid, name);
    char password[SETUP_PASSWORD_LENGTH + 1];
    esp_err_t err = settings_get_setup_password(password);
    if (err)
        ESP_LOGW(TAG, "The setup password will change: %s",
                 esp_err_to_name(err));
    strcpy((char *)config.ap.password, password);
    err = esp_wifi_set_mode(WIFI_MODE_AP);
    if (!err)
        err = esp_wifi_set_config(WIFI_IF_AP, &config);
    if (!err)
        err = esp_wifi_start();
    if (!err)
        err = esp_wifi_set_bandwidth(WIFI_IF_AP, WIFI_BW_HT20);
    if (!err)
        // The only place where this password can be read
        ESP_LOGW(TAG, "Setup network %s, password %s, then http://192.168.4.1/",
                 name, password);
    return err;
}

static esp_err_t start_station(const struct settings *s)
{
    wifi_config_t config = {
        .sta = {
            .scan_method = WIFI_ALL_CHANNEL_SCAN,
            .sort_method = WIFI_CONNECT_AP_BY_SIGNAL,
        },
    };
    // These fields need no final zero when they are full
    memcpy(config.sta.ssid, s->wifi_ssid, strlen(s->wifi_ssid));
    memcpy(config.sta.password, s->wifi_password, strlen(s->wifi_password));
    esp_err_t err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (!err)
        err = esp_wifi_set_config(WIFI_IF_STA, &config);
    if (!err)
        err = esp_wifi_start();
    if (!err)
        // Saving power would delay the pictures
        err = esp_wifi_set_ps(WIFI_PS_NONE);
    if (!err)
        // Wide channels are too sensitive to the noise of the camera
        err = esp_wifi_set_bandwidth(WIFI_IF_STA, WIFI_BW_HT20);
    if (!err)
        err = esp_wifi_connect();
    ESP_LOGI(TAG, "Connecting to the WiFi of the settings");
    return err;
}

static void apply_settings(void)
{
    struct settings s;
    settings_get(&s);
    is_setup = true; // no reconnection while we stop
    esp_timer_stop(retry_timer);
    esp_wifi_stop();
    is_connected = false;
    is_setup = !s.wifi_ssid[0];
    esp_err_t err = is_setup ? start_setup() : start_station(&s);
    if (err)
        ESP_LOGE(TAG, "WiFi: %s", esp_err_to_name(err));
}

// Applies the changes, and watches the BOOT button: held for 5 seconds, it
// forgets the WiFi. Holding it during a reset does something else (flashing).
static void network_task(void *arg)
{
    int held = 0;
    for (;;) {
        if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(BUTTON_POLL_MS))) {
            // Let the web server send its answer first
            vTaskDelay(pdMS_TO_TICKS(500));
            apply_settings();
        }
        if (gpio_get_level(BOOT_BUTTON)) {
            held = 0;
        } else if (++held == BUTTON_HOLD_MS / BUTTON_POLL_MS) {
            ESP_LOGW(TAG, "BOOT button: forget the WiFi");
            if (!settings_forget_wifi())
                apply_settings();
        }
    }
}

void network_update(void)
{
    xTaskNotifyGive(network_task_handle);
}

void network_get_status(struct network_status *st)
{
    memset(st, 0, sizeof(*st));
    st->setup = is_setup;
    st->connected = is_connected;
    wifi_ap_record_t ap;
    if (st->connected && !esp_wifi_sta_get_ap_info(&ap))
        st->rssi = ap.rssi;
    esp_netif_ip_info_t info = {0};
    esp_netif_get_ip_info(is_setup ? ap_netif : sta_netif, &info);
    snprintf(st->ip, sizeof(st->ip), IPSTR, IP2STR(&info.ip));
}

esp_err_t network_start(void)
{
    uint8_t mac[6];
    esp_err_t err = esp_read_mac(mac, ESP_MAC_WIFI_STA);
    if (err)
        return err;
    snprintf(name, sizeof(name), "ESPCAM-%02X%02X", mac[4], mac[5]);
    if ((err = esp_netif_init()) || (err = esp_event_loop_create_default()))
        return err;
    sta_netif = esp_netif_create_default_wifi_sta();
    ap_netif = esp_netif_create_default_wifi_ap();
    if (!sta_netif || !ap_netif)
        return ESP_ERR_NO_MEM;
    esp_netif_set_hostname(sta_netif, name);

    const esp_timer_create_args_t timer = {
        .callback = on_retry, .name = "wifi_retry",
    };
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    // The settings are in settings.c
    init.nvs_enable = 1; // radio calibration
    if ((err = esp_timer_create(&timer, &retry_timer))
        || (err = esp_wifi_init(&init))
        || (err = esp_wifi_set_storage(WIFI_STORAGE_RAM))
        || (err = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                             on_event, NULL))
        || (err = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                             on_event, NULL)))
        return err;

    const gpio_config_t button = {
        .pin_bit_mask = 1ULL << BOOT_BUTTON,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    if ((err = gpio_config(&button)))
        return err;
    apply_settings();
    if (xTaskCreatePinnedToCore(network_task, "network", 4096, NULL, 4,
                                &network_task_handle, VIDEO_CORE) != pdPASS)
        return ESP_ERR_NO_MEM;
    return ESP_OK;
}
