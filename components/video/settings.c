// Settings kept in flash
//
// This file may be distributed under the terms of the GNU GPLv3 license.

#include <pthread.h>
#include <stddef.h>
#include <string.h>
#include "esp_random.h"
#include "mbedtls/constant_time.h"
#include "mbedtls/pkcs5.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "private.h"

#define NAMESPACE "video"
#define HASH_ROUNDS 5000
// The first settings are saved together, and lost if their size changes: with
// them the WiFi. The ones added since have their own key, so that a board can
// be updated, or go back to its previous firmware, and keep its settings.
#define FIRST_SETTINGS_SIZE offsetof(struct settings, adapt)

struct admin {
    uint8_t salt[16], hash[32];
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct settings current = {
    .size = 2, .quality = 12, .adapt = true,
};
static struct admin admin;
static bool has_admin;

// A setting that is absent, or was saved by another version, keeps its default
static void load(nvs_handle_t h, const char *key, void *data, size_t size)
{
    uint8_t buf[sizeof(struct settings)];
    size_t len = sizeof(buf);
    if (!nvs_get_blob(h, key, buf, &len) && len == size)
        memcpy(data, buf, size);
}

static esp_err_t save(const char *key, const void *data, size_t size)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NAMESPACE, NVS_READWRITE, &h);
    if (err)
        return err;
    err = data ? nvs_set_blob(h, key, data, size) : nvs_erase_key(h, key);
    if (err == ESP_ERR_NVS_NOT_FOUND)
        err = ESP_OK;
    if (!err)
        err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t settings_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES
        || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        err = nvs_flash_erase();
        if (!err)
            err = nvs_flash_init();
    }
    if (err)
        return err;
    nvs_handle_t h;
    err = nvs_open(NAMESPACE, NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND)
        // Nothing saved yet
        return ESP_OK;
    if (err)
        return err;
    load(h, "settings", &current, FIRST_SETTINGS_SIZE);
    load(h, "adapt", &current.adapt, sizeof(current.adapt));
    struct admin a = {0}, none = {0};
    load(h, "admin", &a, sizeof(a));
    has_admin = memcmp(&a, &none, sizeof(a)) != 0;
    admin = a;
    nvs_close(h);
    return ESP_OK;
}

void settings_get(struct settings *s)
{
    pthread_mutex_lock(&lock);
    *s = current;
    pthread_mutex_unlock(&lock);
}

esp_err_t settings_save(const struct settings *s)
{
    pthread_mutex_lock(&lock);
    esp_err_t err = save("settings", s, FIRST_SETTINGS_SIZE);
    if (!err)
        err = save("adapt", &s->adapt, sizeof(s->adapt));
    if (!err)
        current = *s;
    pthread_mutex_unlock(&lock);
    return err;
}

esp_err_t settings_forget_wifi(void)
{
    struct settings s;
    settings_get(&s);
    memset(s.wifi_ssid, 0, sizeof(s.wifi_ssid));
    memset(s.wifi_password, 0, sizeof(s.wifi_password));
    esp_err_t err = settings_save(&s);
    if (err)
        return err;
    pthread_mutex_lock(&lock);
    err = save("admin", NULL, 0);
    if (!err)
        has_admin = false;
    pthread_mutex_unlock(&lock);
    return err;
}

static bool hash_password(const char *password, const uint8_t *salt,
                          uint8_t *hash)
{
    return !mbedtls_pkcs5_pbkdf2_hmac_ext(
        MBEDTLS_MD_SHA256, (const uint8_t *)password, strlen(password), salt,
        sizeof(admin.salt), HASH_ROUNDS, sizeof(admin.hash), hash);
}

esp_err_t settings_set_admin(const char *password)
{
    struct admin a;
    esp_fill_random(a.salt, sizeof(a.salt));
    if (!hash_password(password, a.salt, a.hash))
        return ESP_FAIL;
    pthread_mutex_lock(&lock);
    esp_err_t err = save("admin", &a, sizeof(a));
    if (!err) {
        admin = a;
        has_admin = true;
    }
    pthread_mutex_unlock(&lock);
    return err;
}

esp_err_t settings_get_setup_password(char password[SETUP_PASSWORD_LENGTH + 1])
{
    // Easy to type, and nothing that looks like something else
    static const char letters[] = "abcdefghjkmnpqrstuvwxyz23456789";
    static char saved[SETUP_PASSWORD_LENGTH + 1];
    esp_err_t err = ESP_OK;
    pthread_mutex_lock(&lock);
    nvs_handle_t h;
    if (!saved[0] && !nvs_open(NAMESPACE, NVS_READONLY, &h)) {
        load(h, "setup", saved, sizeof(saved));
        nvs_close(h);
    }
    if (!saved[0]) {
        for (int i = 0; i < SETUP_PASSWORD_LENGTH; i++)
            saved[i] = letters[esp_random() % (sizeof(letters) - 1)];
        err = save("setup", saved, sizeof(saved));
    }
    memcpy(password, saved, sizeof(saved));
    pthread_mutex_unlock(&lock);
    return err;
}

bool settings_check_admin(const char *password)
{
    pthread_mutex_lock(&lock);
    struct admin a = admin;
    bool usable = has_admin;
    pthread_mutex_unlock(&lock);
    uint8_t hash[sizeof(a.hash)];
    return usable && hash_password(password, a.salt, hash)
        && !mbedtls_ct_memcmp(hash, a.hash, sizeof(hash));
}
