#include "feed_config.h"
#include "nvs.h"
#include "settings.h"
#include <string.h>

// Separate NVS key for the Beast endpoint, independent of the Wi-Fi settings blob.
#define FEED_CONFIG_NVS_KEY "beast_v1"
// Default TCP port used while no endpoint has been saved.
#define FEED_CONFIG_DEFAULT_PORT 30004

// Persist only endpoint fields; the forwarding switch applies to one boot.
typedef struct {
    // Canonical dotted-decimal IPv4 address, zero-filled after its terminator.
    char host[16];
    // TCP destination port.
    uint16_t port;
} stored_endpoint_t;

// Accept only four canonical decimal octets of a unicast IPv4 address.
static bool host_valid(const char *host)
{
    // Walk each octet without accepting signs, spaces or leading zeros.
    const char *p = host;
    for (unsigned part = 0; part < 4; part++) {
        if (*p < '0' || *p > '9') return false;
        // Parse one bounded decimal octet.
        const char *start = p;
        unsigned value = 0, digits = 0;
        while (*p >= '0' && *p <= '9') {
            if (++digits > 3) return false;
            value = value * 10 + (unsigned)(*p++ - '0');
        }
        if ((digits > 1 && *start == '0') || value > 255) return false;
        // Reject unspecified, loopback, multicast and reserved first octets.
        if (!part && (value == 0 || value == 127 || value >= 224)) return false;
        if (part == 3) return *p == '\0';
        if (*p++ != '.') return false;
    }
    return false;
}

// Check one endpoint. An empty host is valid only while forwarding is disabled.
static bool endpoint_valid(const char *host, size_t size, uint16_t port, bool enabled)
{
    // Require a bounded string and nonzero TCP port before inspecting the host.
    if (!port || !memchr(host, '\0', size)) return false;
    return host[0] ? host_valid(host) : !enabled;
}

// Initialize an unconfigured endpoint that cannot open a socket.
static void set_defaults(feed_config_t *out)
{
    // Zero all bytes so the host is empty and the bool is a valid false.
    memset(out, 0, sizeof(*out));
    out->port = FEED_CONFIG_DEFAULT_PORT;
    out->enabled = false;
}

esp_err_t feed_config_load(feed_config_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    // Open the namespace initialized by settings for this boot.
    nvs_handle_t h;
    esp_err_t err = nvs_open(SETTINGS_NVS_NAMESPACE, NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        set_defaults(out);
        return ESP_OK;
    }
    if (err != ESP_OK) return err;
    // Read the fixed endpoint record without loading a stored bool.
    stored_endpoint_t stored = {0};
    size_t size = sizeof(stored);
    err = nvs_get_blob(h, FEED_CONFIG_NVS_KEY, &stored, &size);
    nvs_close(h);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        set_defaults(out);
        return ESP_OK;
    }
    if (err == ESP_ERR_NVS_INVALID_LENGTH) return ESP_ERR_INVALID_ARG;
    if (err != ESP_OK) return err;
    // Reject mismatched sizes and invalid stored endpoints.
    if (size != sizeof(stored) ||
        !endpoint_valid(stored.host, sizeof(stored.host), stored.port, false))
        return ESP_ERR_INVALID_ARG;
    // Publish only the validated endpoint and always start disabled.
    memset(out, 0, sizeof(*out));
    memcpy(out->host, stored.host, strlen(stored.host) + 1);
    out->port = stored.port;
    out->enabled = false;
    return ESP_OK;
}

esp_err_t feed_config_save(const feed_config_t *cfg)
{
    if (!cfg || !endpoint_valid(cfg->host, sizeof(cfg->host), cfg->port, cfg->enabled))
        return ESP_ERR_INVALID_ARG;
    // Build a zeroed record so only the endpoint reaches NVS.
    stored_endpoint_t stored = {0};
    memcpy(stored.host, cfg->host, strlen(cfg->host) + 1);
    stored.port = cfg->port;
    // Open the initialized settings namespace without touching the Wi-Fi blob.
    nvs_handle_t h;
    esp_err_t err = nvs_open(SETTINGS_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    // Commit the single blob replacement.
    err = nvs_set_blob(h, FEED_CONFIG_NVS_KEY, &stored, sizeof(stored));
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}
