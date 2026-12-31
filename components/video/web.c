// Web server: video, status and settings
//
// This file may be distributed under the terms of the GNU GPLv3 license.

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "private.h"

static const char *TAG = "web";

#define MAX_VIEWERS 3
// A sleeping camera needs about 2.5s for its first picture
#define FRAME_TIMEOUT_MS 6000
#define MIN_ADMIN_LENGTH 8
#define WRONG_ADMIN "Mot de passe d'administration incorrect"

static atomic_int viewers;
static bool (*is_klipper_connected)(void);

/****************************************************************
 * Video
 ****************************************************************/

// Other pages (Fluidd, Valve Oil UI) may show the video
static void allow_other_pages(httpd_req_t *req)
{
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
}

static esp_err_t send_unavailable(httpd_req_t *req, const char *text)
{
    httpd_resp_set_status(req, "503 Service Unavailable");
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_sendstr(req, text);
}

// Each viewer has a task: a slow one only delays itself
static void stream_task(void *arg)
{
    httpd_req_t *req = arg;
    allow_other_pages(req);
    httpd_resp_set_type(req, "multipart/x-mixed-replace;boundary=frame");
    uint32_t number = camera_last_number();
    int64_t last_frame = esp_timer_get_time();
    esp_err_t err = ESP_OK;
    while (!err) {
        struct frame *f = camera_get_frame(number, FRAME_TIMEOUT_MS);
        if (!f) {
            // The camera may come back, but do not keep a dead viewer for ever
            if (esp_timer_get_time() - last_frame > 30000000)
                break;
            continue;
        }
        last_frame = esp_timer_get_time();
        number = f->number;
        char head[96];
        int len = snprintf(head, sizeof(head),
                           "\r\n--frame\r\nContent-Type: image/jpeg\r\n"
                           "Content-Length: %u\r\n\r\n", (unsigned)f->len);
        err = httpd_resp_send_chunk(req, head, len);
        if (!err)
            err = httpd_resp_send_chunk(req, (const char *)f->data, f->len);
        camera_release_frame(f);
        if (!err)
            camera_report_send(esp_timer_get_time() - last_frame);
    }
    if (!err)
        httpd_resp_send_chunk(req, NULL, 0);
    int fd = httpd_req_to_sockfd(req);
    httpd_handle_t server = req->handle;
    httpd_req_async_handler_complete(req);
    httpd_sess_trigger_close(server, fd);
    atomic_fetch_sub(&viewers, 1);
    vTaskDelete(NULL);
}

static esp_err_t get_stream(httpd_req_t *req)
{
    if (atomic_fetch_add(&viewers, 1) >= MAX_VIEWERS) {
        atomic_fetch_sub(&viewers, 1);
        return send_unavailable(req, "Too many viewers");
    }
    // Otherwise the end of each picture waits for an acknowledgment
    int on = 1;
    setsockopt(httpd_req_to_sockfd(req), IPPROTO_TCP, TCP_NODELAY, &on,
               sizeof(on));
    httpd_req_t *copy;
    esp_err_t err = httpd_req_async_handler_begin(req, &copy);
    if (!err) {
        if (xTaskCreatePinnedToCore(stream_task, "stream", 4096, copy, 5, NULL,
                                    VIDEO_CORE) == pdPASS)
            return ESP_OK;
        httpd_req_async_handler_complete(copy);
    }
    atomic_fetch_sub(&viewers, 1);
    return send_unavailable(req, "Not enough memory");
}

static esp_err_t get_snapshot(httpd_req_t *req)
{
    allow_other_pages(req);
    struct frame *f = camera_get_frame(camera_last_number(), FRAME_TIMEOUT_MS);
    if (!f) {
        struct camera_status st;
        camera_get_status(&st);
        return send_unavailable(req, st.error ? st.error : "No picture");
    }
    httpd_resp_set_type(req, "image/jpeg");
    esp_err_t err = httpd_resp_send(req, (const char *)f->data, f->len);
    camera_release_frame(f);
    return err;
}

/****************************************************************
 * Status and settings
 ****************************************************************/

static esp_err_t get_status(httpd_req_t *req)
{
    struct camera_status cam;
    struct network_status net;
    struct settings s;
    camera_get_status(&cam);
    network_get_status(&net);
    settings_get(&s);

    cJSON *root = cJSON_CreateObject();
    cJSON *c = cJSON_AddObjectToObject(root, "camera");
    if (cam.sensor)
        cJSON_AddStringToObject(c, "sensor", cam.sensor);
    else
        cJSON_AddNullToObject(c, "sensor");
    if (cam.error)
        cJSON_AddStringToObject(c, "error", cam.error);
    else
        cJSON_AddNullToObject(c, "error");
    cJSON_AddNumberToObject(c, "fps", (int)(cam.fps * 10 + .5) / 10.);
    cJSON_AddNumberToObject(c, "frames", cam.frames);
    cJSON_AddNumberToObject(c, "dropped", cam.dropped);
    cJSON_AddNumberToObject(c, "quality", cam.quality);
    cJSON_AddNumberToObject(c, "viewers", atomic_load(&viewers));
    cJSON *n = cJSON_AddObjectToObject(root, "wifi");
    cJSON_AddBoolToObject(n, "setup", net.setup);
    cJSON_AddBoolToObject(n, "connected", net.connected);
    cJSON_AddNumberToObject(n, "rssi", net.rssi);
    cJSON_AddStringToObject(n, "ip", net.ip);
    cJSON *m = cJSON_AddObjectToObject(root, "memory");
    cJSON_AddNumberToObject(m, "internal",
                            heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(m, "internal_min",
                            heap_caps_get_minimum_free_size(
                                MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(m, "psram",
                            heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    // The WiFi name and the passwords are not for everybody
    cJSON *o = cJSON_AddObjectToObject(root, "settings");
    cJSON *sizes = cJSON_AddArrayToObject(o, "sizes");
    for (int i = 0; i < camera_size_count; i++)
        cJSON_AddItemToArray(sizes, cJSON_CreateString(camera_sizes[i].name));
    cJSON_AddNumberToObject(o, "size", s.size);
    cJSON_AddNumberToObject(o, "quality", s.quality);
    cJSON_AddNumberToObject(o, "rotate", s.rotate);
    cJSON_AddNumberToObject(o, "brightness", s.brightness);
    cJSON_AddBoolToObject(o, "adapt", s.adapt);
    const esp_app_desc_t *app = esp_app_get_description();
    char built[40];
    snprintf(built, sizeof(built), "%s %s", app->date, app->time);
    cJSON *fw = cJSON_AddObjectToObject(root, "firmware");
    cJSON_AddStringToObject(fw, "version", app->version);
    cJSON_AddStringToObject(fw, "built", built);
    cJSON_AddStringToObject(fw, "slot", esp_ota_get_running_partition()->label);
    cJSON_AddBoolToObject(root, "klipper", is_klipper_connected());
    cJSON_AddNumberToObject(root, "uptime", esp_timer_get_time() / 1000000);
    char *text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!text)
        return send_unavailable(req, "Not enough memory");
    allow_other_pages(req);
    httpd_resp_set_type(req, "application/json");
    esp_err_t err = httpd_resp_sendstr(req, text);
    cJSON_free(text);
    return err;
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    c |= 0x20;
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

// Decode a value sent by a browser. Returns false if it is too long.
static bool decode(const char *raw, char *out, size_t size)
{
    size_t n = 0;
    for (const char *p = raw; *p; p++) {
        char c = *p;
        if (c == '+') {
            c = ' ';
        } else if (c == '%') {
            int high = hex_digit(p[1]);
            int low = high < 0 ? -1 : hex_digit(p[2]);
            if (low < 0)
                return false;
            c = high << 4 | low;
            p += 2;
        }
        if (!c || n + 1 >= size)
            return false;
        out[n++] = c;
    }
    out[n] = 0;
    return true;
}

// Read a field of a form. Returns false if it is absent or too long.
static bool get_field(const char *form, const char *key, char *out, size_t size)
{
    char raw[256];
    return !httpd_query_key_value(form, key, raw, sizeof(raw))
        && decode(raw, out, size);
}

// Read a number of a form if it is there. Returns false if it is not valid.
static bool get_number(const char *form, const char *key, int min, int max,
                       int *value)
{
    char text[8], *end;
    if (!get_field(form, key, text, sizeof(text)))
        return true;
    long v = strtol(text, &end, 10);
    if (end == text || *end || v < min || v > max)
        return false;
    *value = v;
    return true;
}

static esp_err_t send_text(httpd_req_t *req, const char *status,
                           const char *text)
{
    ESP_LOGI(TAG, "%s: %s", req->uri, status);
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_sendstr(req, text);
}

// Read the form. On error, sends an answer and returns false.
static bool read_form(httpd_req_t *req, char *form, size_t size)
{
    if (req->content_len >= size) {
        send_text(req, "413 Payload Too Large", "Formulaire trop long");
        return false;
    }
    size_t done = 0;
    while (done < req->content_len) {
        int n = httpd_req_recv(req, form + done, req->content_len - done);
        if (n <= 0)
            return false;
        done += n;
    }
    form[done] = 0;
    return true;
}

static bool check_admin(httpd_req_t *req, const char *password)
{
    if (password && settings_check_admin(password))
        return true;
    // Slow down those who guess
    vTaskDelay(pdMS_TO_TICKS(1000));
    send_text(req, "403 Forbidden", WRONG_ADMIN);
    return false;
}

static esp_err_t post_settings(httpd_req_t *req)
{
    char form[512];
    if (!read_form(req, form, sizeof(form)))
        return ESP_FAIL;
    char admin[65];
    if (!check_admin(req, get_field(form, "admin", admin, sizeof(admin))
                          ? admin : NULL))
        return ESP_OK;
    struct settings s;
    settings_get(&s);
    int size = s.size, quality = s.quality, rotate = s.rotate;
    int brightness = s.brightness, adapt = s.adapt;
    if (!get_number(form, "size", 0, camera_size_count - 1, &size)
        || !get_number(form, "quality", 4, 40, &quality)
        || !get_number(form, "rotate", 0, 3, &rotate)
        || !get_number(form, "brightness", -2, 2, &brightness)
        || !get_number(form, "adapt", 0, 1, &adapt))
        return send_text(req, "400 Bad Request", "Réglage non valide");
    s.size = size;
    s.quality = quality;
    s.rotate = rotate;
    s.brightness = brightness;
    s.adapt = adapt;
    if (settings_save(&s))
        return send_text(req, "500 Internal Server Error",
                         "Enregistrement impossible");
    camera_update();
    return send_text(req, "200 OK", "Réglages enregistrés");
}

// Only on the setup network, whose password is on the serial port
static esp_err_t post_wifi(httpd_req_t *req)
{
    struct network_status net;
    network_get_status(&net);
    if (!net.setup)
        return send_text(req, "403 Forbidden",
                         "Appuyer 5 s sur BOOT pour changer de WiFi");
    char form[1024], admin[65];
    if (!read_form(req, form, sizeof(form)))
        return ESP_FAIL;
    struct settings s;
    settings_get(&s);
    memset(s.wifi_ssid, 0, sizeof(s.wifi_ssid));
    memset(s.wifi_password, 0, sizeof(s.wifi_password));
    if (!get_field(form, "ssid", s.wifi_ssid, sizeof(s.wifi_ssid))
        || !s.wifi_ssid[0]
        || !get_field(form, "password", s.wifi_password,
                      sizeof(s.wifi_password)))
        return send_text(req, "400 Bad Request",
                         "Nom ou mot de passe WiFi non valide");
    if (!get_field(form, "admin", admin, sizeof(admin))
        || strlen(admin) < MIN_ADMIN_LENGTH)
        return send_text(req, "400 Bad Request",
                         "Mot de passe d'administration : 8 à 64 caractères");
    if (settings_set_admin(admin) || settings_save(&s))
        return send_text(req, "500 Internal Server Error",
                         "Enregistrement impossible");
    esp_err_t err = send_text(req, "200 OK",
                              "Enregistré. La carte rejoint ton WiFi.");
    network_update();
    return err;
}

/****************************************************************
 * Update of the firmware
 ****************************************************************/

// A browser only shows the answer once it has sent the whole file: read the rest
static void skip_body(httpd_req_t *req)
{
    char buf[512];
    int64_t end = esp_timer_get_time() + 30000000;
    while (esp_timer_get_time() < end
           && httpd_req_recv(req, buf, sizeof(buf)) > 0)
        ;
}

static esp_err_t refuse_update(httpd_req_t *req, const char *status,
                               const char *text)
{
    skip_body(req);
    send_text(req, status, text);
    return ESP_FAIL;
}

// Write the body of the request to the unused slot. Returns NULL if all is
// well, or else what to tell the user.
static const char *receive_firmware(httpd_req_t *req,
                                    const esp_partition_t *slot)
{
    static const char write_error[] = "Écriture impossible";
    static const char wrong_file[] =
        "Ce fichier n'est pas un firmware complet pour cette carte";
    esp_ota_handle_t ota;
    char *buf = malloc(4096);
    if (!buf)
        return "Mémoire insuffisante";
    if (esp_ota_begin(slot, OTA_WITH_SEQUENTIAL_WRITES, &ota)) {
        free(buf);
        return write_error;
    }
    const char *error = NULL;
    size_t left = req->content_len;
    int timeouts = 0;
    while (left && !error) {
        int n = httpd_req_recv(req, buf, left < 4096 ? left : 4096);
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 6)
            continue;
        if (n <= 0) {
            error = "Envoi interrompu";
        } else if (is_klipper_connected()) {
            error = "Klipper vient de se connecter : mise à jour annulée";
        } else {
            timeouts = 0;
            left -= n;
            esp_err_t err = esp_ota_write(ota, buf, n);
            if (err)
                error = err == ESP_ERR_OTA_VALIDATE_FAILED ? wrong_file
                                                           : write_error;
        }
    }
    free(buf);
    if (error) {
        esp_ota_abort(ota);
        return error;
    }
    // Checks that the file is complete and made for this chip
    if (esp_ota_end(ota))
        return wrong_file;
    esp_app_desc_t desc;
    if (esp_ota_get_partition_description(slot, &desc)
        || strcmp(desc.project_name, esp_app_get_description()->project_name))
        return wrong_file;
    return NULL;
}

// The body is the firmware itself. The password is in a header: other web sites
// cannot send it without the agreement of the board.
static esp_err_t post_update(httpd_req_t *req)
{
    char raw[256], admin[65];
    bool has_password = !httpd_req_get_hdr_value_str(req, "X-Admin-Password",
                                                     raw, sizeof(raw))
        && decode(raw, admin, sizeof(admin));
    if (!has_password || !settings_check_admin(admin))
        return refuse_update(req, "403 Forbidden", WRONG_ADMIN);
    if (is_klipper_connected())
        return refuse_update(req, "409 Conflict",
                             "Klipper utilise la carte : l'arrêter d'abord");
    const esp_partition_t *slot = esp_ota_get_next_update_partition(NULL);
    if (!slot || !req->content_len || req->content_len > slot->size)
        return refuse_update(req, "400 Bad Request", "Fichier non valide");
    ESP_LOGW(TAG, "Update: %u bytes to %s", (unsigned)req->content_len,
             slot->label);
    const char *error = receive_firmware(req, slot);
    if (error)
        return refuse_update(req, "400 Bad Request", error);
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (esp_ota_set_boot_partition(slot))
        return refuse_update(req, "500 Internal Server Error",
                             "Mise à jour impossible");
    send_text(req, "200 OK", "Mise à jour reçue. La carte redémarre.");
    vTaskDelay(pdMS_TO_TICKS(500));
    if (is_klipper_connected()) {
        // It came back at the last moment: do not stop a print
        ESP_LOGE(TAG, "Klipper is connected: update cancelled");
        esp_ota_set_boot_partition(running);
        return ESP_FAIL;
    }
    esp_restart();
}

static esp_err_t get_page(httpd_req_t *req)
{
    extern const char page[] asm("_binary_index_html_start");
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_sendstr(req, page);
}

esp_err_t web_start(bool (*klipper_connected)(void))
{
    is_klipper_connected = klipper_connected;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.core_id = VIDEO_CORE;
    config.stack_size = 8192;
    config.max_open_sockets = 10;
    config.lru_purge_enable = true;
    httpd_handle_t server;
    esp_err_t err = httpd_start(&server, &config);
    if (err)
        return err;
    static const httpd_uri_t pages[] = {
        {.uri = "/", .method = HTTP_GET, .handler = get_page},
        {.uri = "/stream", .method = HTTP_GET, .handler = get_stream},
        {.uri = "/snapshot", .method = HTTP_GET, .handler = get_snapshot},
        {.uri = "/status", .method = HTTP_GET, .handler = get_status},
        {.uri = "/settings", .method = HTTP_POST, .handler = post_settings},
        {.uri = "/wifi", .method = HTTP_POST, .handler = post_wifi},
        {.uri = "/update", .method = HTTP_POST, .handler = post_update},
    };
    for (int i = 0; i < sizeof(pages) / sizeof(pages[0]) && !err; i++)
        err = httpd_register_uri_handler(server, &pages[i]);
    ESP_LOGI(TAG, "Ready");
    return err;
}
