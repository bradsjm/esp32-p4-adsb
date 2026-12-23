#include "settings.h"
#include "nvs_flash.h"
#include <string.h>
#include <ctype.h>

// Reject empty, unterminated and control-bearing fields.
static bool text_valid(const char *s, size_t size)
{
    if (!*s || !memchr(s, 0, size)) return false;
    while (*s) if (iscntrl((unsigned char)*s++)) return false;
    return true;
}

// Check all fields before using a persisted or proposed record.
bool settings_valid(const settings_t *cfg)
{
    if (cfg->version != SETTINGS_VERSION ||
        !text_valid(cfg->device_name, sizeof(cfg->device_name)) ||
        !text_valid(cfg->hostname, sizeof(cfg->hostname))) return false;
    // Identity-only records carry empty credentials. A named network must terminate.
    if (cfg->wifi_ssid[0] ? !text_valid(cfg->wifi_ssid, sizeof(cfg->wifi_ssid)) : cfg->wifi_password[0]) return false;
    // Validate a single DNS label.
    const char *host = cfg->hostname;
    if (*host == '-' || host[strlen(host)-1] == '-') return false;
    while (*host) {
        if (!isalnum((unsigned char)*host) && *host != '-') return false;
        ++host;
    }
    // Allow open networks or a passphrase that fits the hosted driver.
    const char *pass = cfg->wifi_password;
    return !*pass || (text_valid(pass, sizeof(cfg->wifi_password)) && strlen(pass) >= 8 && strlen(pass) <= 63);
}

// Leave the caller's defaults untouched if the record cannot be read.
esp_err_t settings_load(settings_t *cfg)
{
    // Open the store once at startup, without an erase fallback.
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) return err;
    // Use a read-only handle to distinguish first use.
    nvs_handle_t h;
    err = nvs_open(SETTINGS_NVS_NAMESPACE, NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (err != ESP_OK) return err;
    // Check the entire NVS blob before adopting its contents.
    settings_t stored = {0};
    // Require the exact current layout.
    size_t size = sizeof(stored);
    err = nvs_get_blob(h, SETTINGS_NVS_KEY, &stored, &size);
    nvs_close(h);
    if (err == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (err != ESP_OK) return err;
    if (size != sizeof(stored) || !settings_valid(&stored)) return ESP_ERR_INVALID_VERSION;
    *cfg = stored;
    return ESP_OK;
}

// Read the separate band key without requiring or altering the credential blob.
esp_err_t settings_load_band(char *band, size_t size)
{
    // Require room for a short policy name and its terminator.
    if (!band || size < 2) return ESP_ERR_INVALID_ARG;
    // Open the store once at startup, without an erase fallback.
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) return err;
    // A missing namespace leaves the caller's default policy in place.
    nvs_handle_t h;
    err = nvs_open(SETTINGS_NVS_NAMESPACE, NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (err != ESP_OK) return err;
    // Read the bounded policy text from its own key.
    size_t len = size;
    err = nvs_get_str(h, SETTINGS_NVS_BAND_KEY, band, &len);
    nvs_close(h);
    // A missing key keeps the caller's default.
    if (err == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    return err;
}

// Write only the confirmed band key so the credential layout stays unchanged.
esp_err_t settings_save_band(const char *band)
{
    // Reject missing or overly long values before opening storage.
    if (!band || !*band || strlen(band) > 15) return ESP_ERR_INVALID_ARG;
    // Scope the write handle to this transaction.
    nvs_handle_t h;
    esp_err_t err = nvs_open(SETTINGS_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_str(h, SETTINGS_NVS_BAND_KEY, band);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

// Use NVS blob replacement rather than separate credential writes.
esp_err_t settings_save(const settings_t *cfg)
{
    // Scope the write handle to this transaction.
    nvs_handle_t h;
    // Propagate storage errors to the management client.
    esp_err_t err = nvs_open(SETTINGS_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(h, SETTINGS_NVS_KEY, cfg, sizeof(*cfg));
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}
