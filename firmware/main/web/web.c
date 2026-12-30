#include "ota.h"
#include "driver/temperature_sensor.h"
#include "health.h"
#include "startup.h"
#include "history.h"
#include "esp_timer.h"
#include "acquisition.h"
#include "feed.h"
#include "decoder.h"
#include "network.h"
#include "metrics.h"
#include "nvs.h"
#include "settings.h"
#if CONFIG_ESP_HOSTED_ENABLED
#include "network_wifi.h"
#endif
#if ADSB_HAS_ETH
#include "network_eth.h"
#endif
#include "lwip/sockets.h"
#include <errno.h>
#include <string.h>
#include <unistd.h>

// Evict idle HTTP clients before they consume the shared socket pool.
#define HTTP_CLIENT_LIMIT 4
// Budget for three HTTP internals, Beast, gateway ping and one spare descriptor.
_Static_assert(CONFIG_LWIP_MAX_SOCKETS >= HTTP_CLIENT_LIMIT + 6, "Insufficient socket headroom");

// Only the HTTP task runs the probe and publishes these per-boot counters.
static unsigned socket_probe_failures;
// Preserve the last failed probe's errno after the pool recovers.
static int socket_probe_errno;

// Independent NVS key for the metrics opt-in, separate from the credential blob.
#define METRICS_NVS_KEY "metrics_v1"

// Only the serialized HTTP task uses this setting after startup.
static bool metrics_opt_in;

// Close rejected uploads rather than draining an arbitrary request body.
esp_err_t reject(httpd_req_t *req, int status, const char *reason)
{
    httpd_resp_set_status(req, status == 400 ? "400 Bad Request" : status == 409 ? "409 Conflict" : "500 Internal Server Error");
    httpd_resp_set_type(req, "text/plain");
    httpd_resp_sendstr(req, reason);
    return ESP_FAIL;
}

// Resolve native IPv4 and IPv4-mapped IPv6 listener addresses.
void local_address(httpd_req_t *req, char address[16])
{
    // The local endpoint proves which interface received the request.
    struct sockaddr_storage addr = {0};
    // Receive the specific address assigned to this connection.
    socklen_t len = sizeof(addr);
    address[0] = 0;
    if (getsockname(httpd_req_to_sockfd(req), (struct sockaddr *)&addr, &len)) return;
    if (addr.ss_family == AF_INET)
        inet_ntop(AF_INET, &((struct sockaddr_in *)&addr)->sin_addr, address, 16);
    else if (addr.ss_family == AF_INET6)
        inet_ntop(AF_INET, &((struct sockaddr_in6 *)&addr)->sin6_addr.s6_addr[12], address, 16);
}

// Release the JSON tree before sending a potentially slow response.
static esp_err_t json(httpd_req_t *req, cJSON *doc)
{
    // Serialize each snapshot once.
    char *body = cJSON_PrintUnformatted(doc);
    cJSON_Delete(doc);
    if (!body) return reject(req, 500, "Not enough memory for the response.");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    // Preserve socket errors for the server loop.
    esp_err_t err = httpd_resp_sendstr(req, body);
    cJSON_free(body);
    return err;
}

// Return the complete receiver snapshot.
static esp_err_t info(httpd_req_t *req)
{
    startup_note(INFO_REQUEST, 0, NULL);
    // Count live clients on the server task, including this request.
    int clients[HTTP_CLIENT_LIMIT];
    // Supply the array capacity and receive the number of active sessions.
    size_t count = HTTP_CLIENT_LIMIT;
    // Attach socket evidence to the normal status snapshot.
    cJSON *doc = diagnostics();
    // Keep client counts separate from the system-wide socket limit.
    cJSON *sockets = cJSON_AddObjectToObject(doc, "sockets");
    if (sockets) {
        cJSON_AddNumberToObject(sockets, "limit", CONFIG_LWIP_MAX_SOCKETS);
        cJSON_AddNumberToObject(sockets, "http_limit", HTTP_CLIENT_LIMIT);
        if (httpd_get_client_list(req->handle, &count, clients) == ESP_OK)
            cJSON_AddNumberToObject(sockets, "http_clients", count);
        cJSON_AddNumberToObject(sockets, "probe_failures", socket_probe_failures);
        cJSON_AddNumberToObject(sockets, "last_errno", socket_probe_errno);
    }
    return json(req, doc);
}

// Keep startup evidence accessible even if the normal status request stalls on network state.
static esp_err_t startup_info(httpd_req_t *req)
{
    return json(req, startup_report());
}

#if CONFIG_ESP_HOSTED_ENABLED
// Scan only on boards with a Wi-Fi backend.
static esp_err_t scan(httpd_req_t *req)
{
    if (boot_locked()) return reject(req, 409, "Wait for the firmware update.");
    // Never touch an inactive station or the button-triggered setup AP.
    const network_t net = network_status();
    if (strcmp(net.transport, "wifi") || net.setup_override) return reject(req, 409, "Scanning is unavailable in this mode.");
    // Bound the result buffer independently of the radio's scan count.
    uint16_t count = 24;
    // Keep scan records off the HTTP task stack.
    wifi_ap_record_t *records = calloc(count, sizeof(*records));
    if (!records) return reject(req, 500, "Not enough memory to scan.");
    // A scan must not interrupt a pending connection.
    esp_err_t err = network_scan(records, &count);
    if (err) {
        free(records);
        return reject(req, err == ESP_ERR_INVALID_STATE ? 409 : 500, "Cannot scan now. Retry or enter the network name.");
    }
    // Return the access points in one response.
    cJSON *doc = cJSON_CreateObject();
    // List every visible network. The radio selects the band.
    cJSON *list = cJSON_AddArrayToObject(doc, "networks");
    // Preserve the signal order from the driver.
    for (unsigned i = 0; i < count; i++) {
        if (!records[i].ssid[0]) continue;
        // One row per visible access point.
        cJSON *item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "ssid", (char *)records[i].ssid);
        cJSON_AddNumberToObject(item, "channel", records[i].primary);
        cJSON_AddNumberToObject(item, "rssi", records[i].rssi);
        cJSON_AddBoolToObject(item, "secure", records[i].authmode != WIFI_AUTH_OPEN);
        cJSON_AddItemToArray(list, item);
    }
    free(records);
    return json(req, doc);
}
#endif

// Reject oversized strings instead of silently changing a network name.
static bool field(cJSON *doc, const char *key, char *dest, size_t size)
{
    // Accept strings only, including an explicit empty password.
    const char *value = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, key));
    return value && strlcpy(dest, value, size) < size;
}

// Change only the Beast endpoint. Do not restart the station.
static esp_err_t beast_settings(httpd_req_t *req, cJSON *doc)
{
    if (boot_recovery() || network_status().stage) return reject(req, 409, "Finish network setup first.");
    // Reject fractional ports before narrowing to the stored integer.
    const cJSON *port = cJSON_GetObjectItemCaseSensitive(doc, "port");
    // Require explicit consent to forward, rather than interpreting strings as booleans.
    const cJSON *enable = cJSON_GetObjectItemCaseSensitive(doc, "enabled");
    // Never reuse omitted fields from a previous configuration.
    feed_config_t next = {0};
    if (!cJSON_IsNumber(port) || port->valuedouble < 1 || port->valuedouble > 65535 ||
        port->valuedouble != port->valueint) return reject(req, 400, "Enter a TCP port from 1 to 65535.");
    if (!cJSON_IsBool(enable) || !field(doc, "host", next.host, sizeof(next.host)))
        return reject(req, 400, "Check the IPv4 address and forwarding setting.");
    next.port = port->valueint;
    next.enabled = cJSON_IsTrue(enable);
    // Require an explicit choice between temporary and saved settings.
    const cJSON *persist = cJSON_GetObjectItemCaseSensitive(doc, "persist");
    if (!cJSON_IsBool(persist)) return reject(req, 400, "Use true or false for persist.");
    // Apply the endpoint only after validating the full request.
    esp_err_t err = feed_configure(&next, cJSON_IsTrue(persist));
    if (err == ESP_ERR_INVALID_ARG) return reject(req, 400, "Enter the server’s IPv4 address.");
    if (err == ESP_ERR_INVALID_STATE) return reject(req, 409, "Beast forwarding is unavailable.");
    if (err) return reject(req, 500, "Could not save Beast settings. Check forwarding before restarting.");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

// Validate the requested gain mode before changing the tuner.
static esp_err_t gain_settings(httpd_req_t *req, cJSON *doc)
{
    if (boot_recovery() || network_status().stage) return reject(req, 409, "Finish network setup first.");
    // Validate before narrowing to the driver unit.
    const cJSON *gain = cJSON_GetObjectItemCaseSensitive(doc, "gain_tenth_db");
    // Never infer a mode from a missing field.
    const cJSON *shadow = cJSON_GetObjectItemCaseSensitive(doc, "shadow_enabled");
    // Select automatic tuning independently of monitoring.
    const cJSON *automatic = cJSON_GetObjectItemCaseSensitive(doc, "automatic_enabled");
    if (!cJSON_IsNumber(gain) || gain->valuedouble != gain->valueint || !cJSON_IsBool(shadow) ||
        !cJSON_IsBool(automatic))
        return reject(req, 400, "Select a fixed gain and measurement mode.");
    // Save only on an explicit request from the dashboard or API.
    const cJSON *persist = cJSON_GetObjectItemCaseSensitive(doc, "persist");
    if (!cJSON_IsBool(persist)) return reject(req, 400, "Use true or false for persist.");
    // A successful response confirms the request, not the subsequent stream start.
    const esp_err_t err = acquisition_configure(gain->valueint, cJSON_IsTrue(shadow), cJSON_IsTrue(automatic));
    if (err == ESP_ERR_INVALID_STATE) return reject(req, 409, "Wait for the tuner to settle. Automatic gain requires a supported tuner and an active decoder.");
    if (err == ESP_ERR_INVALID_ARG) return reject(req, 400, "Select a listed tuner gain.");
    if (cJSON_IsTrue(persist) && acquisition_save())
        return reject(req, 500, "Gain applied. Could not verify the startup setting. Save again before restarting.");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

// Require exactly one complete mask and one explicit persistence decision.
static esp_err_t decoder_settings(httpd_req_t *req, cJSON *doc)
{
    // Count object members to reject duplicate or unexpected keys.
    const cJSON *mask = cJSON_GetObjectItemCaseSensitive(doc, "mask");
    // Never save an implicit default.
    const cJSON *persist = cJSON_GetObjectItemCaseSensitive(doc, "persist");
    if (!cJSON_IsObject(doc) || cJSON_GetArraySize(doc) != 2 || !cJSON_IsBool(persist) ||
        !cJSON_IsNumber(mask) || mask->valuedouble != mask->valueint || !modes_allowed(mask->valueint))
        return reject(req, 400, "Select a valid decoder profile and save mode.");
    if (boot_recovery() || network_status().stage || !decoder_snapshot().available)
        return reject(req, 409, "Decoder unavailable. Check receiver status.");
    decoder_options_apply(mask->valueint);
    if (cJSON_IsTrue(persist) && !decoder_options_save(mask->valueint))
        return reject(req, 500, "Profile requested. Could not verify the startup setting. Save again before restarting.");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

// Return the active opt-in without reading flash on the diagnostics path.
bool metrics_enabled(void)
{
    return metrics_opt_in;
}

// Load the saved opt-in once before the server starts; absent or unreadable stays off.
static void metrics_load(void)
{
    // Open the initialized namespace without creating it on read.
    nvs_handle_t h;
    if (nvs_open(SETTINGS_NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) return;
    // Accept only the exact enabled byte.
    uint8_t enabled = 0;
    // A missing or malformed key keeps the endpoint off.
    const esp_err_t err = nvs_get_u8(h, METRICS_NVS_KEY, &enabled);
    nvs_close(h);
    metrics_opt_in = err == ESP_OK && enabled == 1;
}

// Save the requested opt-in under its own key before changing the active setting.
static esp_err_t metrics_save(bool enabled)
{
    // Open the initialized namespace for one independent write.
    nvs_handle_t h;
    // Report storage failures before applying the setting.
    esp_err_t err = nvs_open(SETTINGS_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err) return err;
    // Store only the exact boolean byte.
    err = nvs_set_u8(h, METRICS_NVS_KEY, enabled ? 1 : 0);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

// Restrict both routes to the confirmed LAN address, never the setup hotspot.
static bool metrics_lan(httpd_req_t *req, network_t *net)
{
    if (boot_recovery()) return false;
    *net = network_status();
    if (!net->configured || net->ap || net->stage || !net->ip[0]) return false;
    // Check the actual listener address rather than a client-supplied header.
    char local[16];
    local_address(req, local);
    return !strcmp(local, net->ip);
}

// Persist the opt-in before applying it to subsequent scrapes.
static esp_err_t metrics_settings(httpd_req_t *req, cJSON *doc)
{
    // Reject changes from an unconfirmed network.
    network_t net;
    if (!metrics_lan(req, &net))
        return reject(req, 409, "Connect and confirm the network first.");
    // Require exactly one explicit boolean with no extra fields.
    const cJSON *enabled = cJSON_GetObjectItemCaseSensitive(doc, "enabled");
    if (!cJSON_IsObject(doc) || cJSON_GetArraySize(doc) != 1 || !cJSON_IsBool(enabled))
        return reject(req, 400, "Send only the enabled setting.");
    // Persist before applying so a storage failure leaves the route unchanged.
    const bool on = cJSON_IsTrue(enabled);
    if (metrics_save(on)) return reject(req, 500, "Cannot save settings to flash.");
    metrics_opt_in = on;
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

// Serve metrics only over the confirmed LAN address and never from recovery or hotspot mode.
static esp_err_t metrics_get(httpd_req_t *req)
{
    // Skip the network manager entirely when monitoring is disabled.
    network_t net;
    if (!metrics_enabled() || !metrics_lan(req, &net)) {
        httpd_resp_set_status(req, "404 Not Found");
        return httpd_resp_sendstr(req, "Not found.");
    }
    // Send metrics using the validated network snapshot.
    return metrics_send(req, &net);
}

#if ADSB_HAS_ETH
// Parse only canonical dotted IPv4, including a blank optional gateway.
static bool ipv4_field(cJSON *doc, const char *key, uint32_t *out, bool optional)
{
    // Round-trip the input so abbreviated and zero-padded forms cannot pass.
    const char *s = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, key));
    if (!s) return false;
    if (!*s) return optional;
    // Allow an omitted route only through the explicit empty string.
    char canonical[16];
    return inet_pton(AF_INET, s, out) == 1 && *out && inet_ntop(AF_INET, out, canonical, sizeof(canonical)) &&
        !strcmp(s, canonical);
}

// Require either the DHCP flag alone or one complete fixed-address record.
static esp_err_t ethernet_settings(cJSON *doc, const char *local, unsigned generation)
{
    // Reject missing or non-boolean flags before selecting the shape.
    const cJSON *dhcp = cJSON_GetObjectItemCaseSensitive(doc, "dhcp");
    if (!cJSON_IsObject(doc) || !cJSON_IsBool(dhcp)) return ESP_ERR_INVALID_ARG;
    // A DHCP request clears the whole tuple.
    ethernet_ipv4_t value = {0};
    if (cJSON_IsTrue(dhcp)) {
        if (cJSON_GetArraySize(doc) != 1) return ESP_ERR_INVALID_ARG;
    } else if (cJSON_GetArraySize(doc) != 4 || !ipv4_field(doc, "ip", &value.ip, false) ||
               !ipv4_field(doc, "netmask", &value.netmask, false) || !ipv4_field(doc, "gateway", &value.gateway, true)) {
        return ESP_ERR_INVALID_ARG;
    }
    return network_save_ethernet(value, local, generation);
}
#endif

// Dispatch exactly one network request. Only station proposals produce a stage ID.
static esp_err_t network_settings(cJSON *doc, const char *local, unsigned generation, uint32_t *id)
{
    if (!cJSON_IsObject(doc)) return ESP_ERR_INVALID_ARG;
    // Exact arity and named fields exclude duplicate and mixed proposals.
    const int count = cJSON_GetArraySize(doc);
    // Use the selected medium, not the presence of a compiled radio.
    const network_t net = network_status();
    // Clear any password bytes beyond the explicit new value.
    settings_t cfg = {.version = SETTINGS_VERSION};
#if ADSB_HAS_ETH
    // Address edits are independent of active station credentials.
    cJSON *ethernet = cJSON_GetObjectItemCaseSensitive(doc, "ethernet");
    if (ethernet) return count == 1 ? ethernet_settings(ethernet, local, generation) : ESP_ERR_INVALID_ARG;
    if (!strcmp(net.transport, "ethernet") && count == 2 && field(doc, "name", cfg.device_name, sizeof(cfg.device_name)) &&
        field(doc, "hostname", cfg.hostname, sizeof(cfg.hostname)))
        return network_save_identity(cfg.device_name, cfg.hostname, local, generation);
#endif
#if CONFIG_ESP_HOSTED_ENABLED
    // A manual hotspot has no running station to reconnect.
    const bool direct = net.setup_override || !strcmp(net.transport, "ethernet");
    // A band edit is a separate operation even if the SSID is unchanged.
    const char *band = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, "wifi_band"));
    if (count == 1 && band)
        return direct ? network_save_wifi(NULL, band, local, generation) : network_stage_band(band, id);
    // Require confirmation from the station address and reject fractional identifiers.
    const cJSON *confirm = cJSON_GetObjectItemCaseSensitive(doc, "confirm");
    if (!direct && count == 1 && cJSON_IsNumber(confirm) && confirm->valuedouble > 0 &&
        confirm->valuedouble <= UINT32_MAX && confirm->valuedouble == (uint32_t)confirm->valuedouble)
        return network_confirm((uint32_t)confirm->valuedouble, local);
    if (count == (direct ? 2 : 4) && field(doc, "ssid", cfg.wifi_ssid, sizeof(cfg.wifi_ssid)) &&
        field(doc, "password", cfg.wifi_password, sizeof(cfg.wifi_password))) {
        if (direct) return network_save_wifi(&cfg, NULL, local, generation);
        if (field(doc, "name", cfg.device_name, sizeof(cfg.device_name)) &&
            field(doc, "hostname", cfg.hostname, sizeof(cfg.hostname))) return network_stage(&cfg, id);
    }
#endif
    return ESP_ERR_INVALID_ARG;
}

// Read one bounded proposal for the requested settings group.
static esp_err_t settings(httpd_req_t *req)
{
    if (boot_locked()) return reject(req, 409, "Wait for the firmware update.");
    // Detect lease changes while receiving a direct save, even if the IP is reused.
    const unsigned generation = network_lease();
    // Bound the complete JSON document including escape sequences.
    char body[1280];
    if (!req->content_len || req->content_len >= sizeof(body)) return reject(req, 400, "Invalid settings length.");
    // TCP may split one request across multiple packets.
    size_t used = 0;
    // Limit the whole request, not just each socket read.
    const int64_t deadline = esp_timer_get_time() + 30000000;
    while (used < req->content_len) {
        // Read only from this request.
        int n = httpd_req_recv(req, body + used, req->content_len - used);
        if (n <= 0 || esp_timer_get_time() >= deadline) return reject(req, 400, "Incomplete settings.");
        used += n;
    }
    body[used] = 0;
    if (strlen(body) != used || strstr(body, "\\u0000")) return reject(req, 400, "Invalid text.");
    // Parse exactly one complete settings document.
    cJSON *doc = cJSON_ParseWithOpts(body, NULL, true);
    if (!doc) return reject(req, 400, "Invalid JSON.");
    // Keep decoder settings out of the network proposal path.
    if (!strcmp(req->uri, "/api/decoder")) {
        // Consume borrowed fields before freeing the request.
        esp_err_t result = decoder_settings(req, doc);
        cJSON_Delete(doc);
        return result;
    }
    // The metrics opt-in is independent of receiver and network configuration.
    if (!strncmp(req->uri, "/api/metrics", sizeof("/api/metrics") - 1)) {
        // Free the request tree after reading the single field.
        esp_err_t result = metrics_settings(req, doc);
        cJSON_Delete(doc);
        return result;
    }
    // Receiver controls are separate from WiFi configuration.
    const bool gain = !strcmp(req->uri, "/api/gain");
    if (gain || !strcmp(req->uri, "/api/beast")) {
        // Free the request tree after all borrowed fields have been copied.
        esp_err_t result = gain ? gain_settings(req, doc) : beast_settings(req, doc);
        cJSON_Delete(doc);
        return result;
    }
    // Resolve the receiving address before any write or deferred join.
    char local[16];
    local_address(req, local);
    // Direct commits and confirmations have no pending stage.
    uint32_t id = 0;
    // Consume borrowed fields before freeing the request.
    esp_err_t err = network_settings(doc, local, generation, &id);
    cJSON_Delete(doc);
    if (err == ESP_ERR_INVALID_STATE) return reject(req, 409, "Check the pending network and reconnect.");
    if (err == ESP_ERR_NOT_SUPPORTED) return reject(req, 400, "Band selection requires a dual-band radio.");
    if (err == ESP_ERR_INVALID_ARG) return reject(req, 400, "Check the network settings and try again.");
    if (err) return reject(req, 500, "Cannot save settings to flash.");
    // Arm the station transition even if the reply cannot be sent.
    cJSON *reply = cJSON_CreateObject();
    if (reply && cJSON_AddNumberToObject(reply, "stage", id)) err = json(req, reply);
    else {
        cJSON_Delete(reply);
        err = reject(req, 500, "Not enough memory for the response.");
    }
#if CONFIG_ESP_HOSTED_ENABLED
    if (id) network_join();
#endif
    return err;
}

// Serve the independent recovery interface or redirect captive portal probes.
static esp_err_t page(httpd_req_t *req)
{
#if !CONFIG_ESP_HOSTED_ENABLED
    // The Wi-Fi scan route does not exist on Ethernet builds.
    if (!strcmp(req->uri, "/api/wifi/scan")) {
        httpd_resp_set_status(req, "404 Not Found");
        return httpd_resp_sendstr(req, "Not found.");
    }
#endif
    if (strcmp(req->uri, "/") && strcmp(req->uri, "/recovery")) {
        httpd_resp_set_status(req, "302 Found");
        httpd_resp_set_hdr(req, "Location", network_status().ap ? "http://192.168.254.1/" : "/");
        return httpd_resp_sendstr(req, "");
    }
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (!boot_recovery() && !strcmp(req->uri, "/")) {
        // Both addresses come from the application linker script.
        extern const char start[] asm("_binary_index_html_gz_start");
        // End of the raw gzip payload.
        extern const char end[] asm("_binary_index_html_gz_end");
        httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
        return httpd_resp_send(req, start, end - start);
    }
    // The recovery page needs no external scripts or styles.
    extern const char recovery[] asm("_binary_recovery_html_start");
    return httpd_resp_sendstr(req, recovery);
}

// Publish the server handle to the network manager after startup.
static _Atomic(httpd_handle_t) probe_server;
// Never build up control messages while the server is busy.
static atomic_bool pending_probe;

// Require both HTTP task progress and room for a fresh TCP socket.
static void probe_complete(void *context)
{
    (void)context;
    // Release the unconnected socket before this task can accept another client.
    const int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0 || close(fd) != 0) {
        socket_probe_errno = errno;
        socket_probe_failures++;
    } else {
        progress_bus.events[HTTP_TICK]++;
    }
    pending_probe = false;
}

// Let the manager submit one probe per second after route registration.
void web_probe(void)
{
    // Keep the schedule private to the single manager task.
    static int64_t next;
    // Acquire the handle only after all routes exist.
    httpd_handle_t server = probe_server;
    if (!server || esp_timer_get_time() < next) return;
    next = esp_timer_get_time() + 1000000;
    if (!atomic_exchange(&pending_probe, true) && httpd_queue_work(server, probe_complete, NULL) != ESP_OK)
        pending_probe = false;
}

// Share one sensor between diagnostics and metrics for the lifetime of the server.
static temperature_sensor_handle_t sensor;

// Never return a previous sample if the driver fails.
bool die_temperature(float *celsius)
{
    return sensor && temperature_sensor_get_celsius(sensor, celsius) == ESP_OK;
}

// Publish the server after registering all management routes.
void web_start(void)
{
    // Load the saved opt-in once before any request can read it.
    metrics_load();
    // A sensor failure must not prevent the management server from starting.
    const temperature_sensor_config_t config = TEMPERATURE_SENSOR_CONFIG_DEFAULT(20, 100);
    if (temperature_sensor_install(&config, &sensor) != ESP_OK) {
        sensor = NULL;
    } else if (temperature_sensor_enable(sensor) != ESP_OK) {
        temperature_sensor_uninstall(sensor);
        sensor = NULL;
    }
    // Only known endpoints can change state.
    const httpd_uri_t routes[] = {
        {"/api/info", HTTP_GET, info, NULL},
        {"/api/startup", HTTP_GET, startup_info, NULL},
#if CONFIG_ESP_HOSTED_ENABLED
        {"/api/wifi/scan", HTTP_GET, scan, NULL},
#endif
        {"/api/settings", HTTP_POST, settings, NULL},
        {"/api/beast", HTTP_POST, settings, NULL}, {"/api/gain", HTTP_POST, settings, NULL},
        {"/api/decoder", HTTP_POST, settings, NULL},
        {"/api/metrics", HTTP_POST, settings, NULL},
        {"/ota", HTTP_POST, ota_request, NULL}, {"/api/ota/confirm", HTTP_POST, ota_request, NULL},
        {"/api/ota/rollback", HTTP_POST, ota_request, NULL},
        {"/api/restart", HTTP_POST, restart_request, NULL},
        {"/api/history.csv", HTTP_GET, history_csv, NULL},
        {"/metrics", HTTP_GET, metrics_get, NULL},
        {"/*", HTTP_GET, page, NULL}
    };
    // One HTTP task serializes settings and firmware mutations.
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 12288;
    cfg.max_uri_handlers = sizeof(routes) / sizeof(*routes);
    cfg.max_open_sockets = HTTP_CLIENT_LIMIT;
    cfg.lru_purge_enable = true;
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    // Keep the server active for this boot.
    httpd_handle_t server;
    ESP_ERROR_CHECK(httpd_start(&server, &cfg));
    // Treat missing routes as a startup failure.
    for (size_t i = 0; i < sizeof(routes)/sizeof(*routes); i++)
        ESP_ERROR_CHECK(httpd_register_uri_handler(server, &routes[i]));
    probe_server = server;
    startup_note(WEB_STARTED, 0, NULL);
}
