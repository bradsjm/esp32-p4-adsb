#include "ota.h"
#include "acquisition.h"
#include "network.h"
#include "esp_chip_info.h"
#include "esp_app_format.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_timer.h"
#include <string.h>

// Return true only for an exact, terminated match with the running project.
bool ota_same_project(const char *candidate)
{
    if (!candidate) return false;
    // The running descriptor always carries a terminated project name.
    const esp_app_desc_t *running = esp_app_get_description();
    // Bound the comparison to the fixed descriptor width.
    const size_t length = strlen(running->project_name);
    return memchr(candidate, 0, sizeof(running->project_name)) &&
        !memcmp(candidate, running->project_name, length + 1);
}

// Validate Panda's project, chip and revision constraints before touching flash.
static bool compatible(const uint8_t *data, size_t length, size_t capacity, unsigned revision)
{
    if (length < 288 || length > capacity || length % 16) return false;
    // The app descriptor follows the image and first segment headers.
    const esp_image_header_t *image = (const void *)data;
    // Require a complete app descriptor in the first segment.
    const esp_image_segment_header_t *segment = (const void *)(data + sizeof(*image));
    // Bound comparisons to fixed-width, null-terminated fields.
    const esp_app_desc_t *desc = (const void *)(data + sizeof(*image) + sizeof(*segment));
    return image->magic == ESP_IMAGE_HEADER_MAGIC && image->segment_count && image->segment_count <= ESP_IMAGE_MAX_SEGMENTS &&
        image->chip_id == CONFIG_IDF_FIRMWARE_CHIP_ID && image->min_chip_rev_full <= revision &&
        (!image->max_chip_rev_full || image->max_chip_rev_full == UINT16_MAX || revision <= image->max_chip_rev_full) &&
        segment->data_len >= sizeof(*desc) && segment->data_len <= length - 32 &&
        desc->magic_word == ESP_APP_DESC_MAGIC_WORD && ota_same_project(desc->project_name) &&
        memchr(desc->version, 0, sizeof(desc->version)) && memchr(desc->date, 0, sizeof(desc->date)) &&
        memchr(desc->idf_ver, 0, sizeof(desc->idf_ver));
}

// Handle fragmented TCP headers and fixed-length confirmation requests.
static bool receive(httpd_req_t *req, void *data, size_t length)
{
    // Bound the complete header or confirmation, even with short reads.
    const int64_t deadline = esp_timer_get_time() + 30000000;
    while (length) {
        // A timeout or closed socket ends this upload.
        int n = httpd_req_recv(req, data, length);
        if (n <= 0 || esp_timer_get_time() >= deadline) return false;
        data = (uint8_t *)data + n;
        length -= n;
    }
    return true;
}

// Send success only after boot selection is durable.
static esp_err_t restart(httpd_req_t *req)
{
    boot_restart();
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true,\"restart_ms\":1000}");
}

// Reject changes that would abandon a staged network or a trial image.
esp_err_t restart_request(httpd_req_t *req)
{
    if (req->content_len) return reject(req, 400, "Send an empty request.");
    if (boot_locked() || network_status().stage || !boot_manual())
        return reject(req, 409, "Finish the network or firmware change before restarting.");
    return restart(req);
}

// Cancel maintenance on every error after the receiver has drained.
static esp_err_t cancel_update(httpd_req_t *req, int code, const char *reason)
{
    acquisition_resume();
    return reject(req, code, reason);
}

// Stream only to the inactive application; never erase the running slot.
static esp_err_t upload(httpd_req_t *req, const esp_partition_t *other)
{
    // Match the Panda raw upload contract.
    char type[16];
    if (httpd_req_get_hdr_value_str(req, "OTA-Type", type, sizeof(type)) || strcmp(type, "ota_fw"))
        return reject(req, 400, "Expected OTA-Type: ota_fw.");
    // Reuse one aligned block for the header and subsequent writes.
    _Alignas(4) uint8_t block[2048];
    // Check the actual target revision, not only the SDK minimum.
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    if (req->content_len < 288 || req->content_len > other->size || !receive(req, block, 288) ||
        !compatible(block, req->content_len, other->size, chip.revision))
        return reject(req, 400, "Select an ADS-B P4 application for this chip revision.");
    if (!acquisition_pause()) return reject(req, 409, "Receiver did not stop. Try again.");
    // Sequential writes defer erasure until metadata invalidation is checked.
    esp_ota_handle_t handle;
    if (esp_ota_begin(other, OTA_WITH_SEQUENTIAL_WRITES, &handle)) return cancel_update(req, 500, "Cannot start the update.");
    // Refuse to overwrite an image still advertised as valid.
    esp_ota_img_states_t state;
    // The blank inactive entry normally returns NOT_FOUND.
    esp_err_t err = esp_ota_get_state_partition(other, &state);
    if (err != ESP_ERR_NOT_FOUND && (err || state == ESP_OTA_IMG_VALID)) {
        esp_ota_abort(handle);
        return cancel_update(req, 500, "Cannot clear the previous slot state.");
    }
    err = esp_ota_write(handle, block, 288);
    // Keep uploads bounded even when a client trickles bytes.
    int64_t deadline = esp_timer_get_time() + 180000000;
    // Account for every byte before changing boot selection.
    size_t remaining = req->content_len - 288;
    while (!err && remaining && esp_timer_get_time() < deadline) {
        // Allow the last block to be shorter.
        int n = httpd_req_recv(req, (char *)block, remaining < sizeof(block) ? remaining : sizeof(block));
        if (n <= 0) break;
        err = esp_ota_write(handle, block, n);
        remaining -= n;
    }
    if (err || remaining) {
        esp_ota_abort(handle);
        return cancel_update(req, err ? 500 : 400, err ? "Cannot write the update." : "Incomplete upload.");
    }
    if (esp_ota_end(handle)) return cancel_update(req, 400, "Image verification failed.");
    if (esp_ota_set_boot_partition(other)) return cancel_update(req, 500, "Cannot select the new image.");
    return restart(req);
}

// Check under the network lock after reserving maintenance so a racing roam cannot interrupt OTA.
static bool reserve_update(unsigned generation)
{
    if (!boot_update_begin()) return false;
    // A handover can start between the request snapshot and the boot reservation.
    const network_t current = network_status();
    if (!current.roaming && current.generation == generation) return true;
    boot_update_cancel();
    return false;
}

// Serialize all firmware operations on the HTTP server task.
esp_err_t ota_request(httpd_req_t *req)
{
    // Require a saved working station for remote trials.
    network_t net = network_status();
    if (!net.configured || net.stage || !net.ip[0]) return reject(req, 409, "Connect and confirm the network first.");
    if (!strcmp(req->uri, "/api/ota/confirm")) {
        // Compare the entire ELF digest, not the version or build date.
        char expected[64], actual[65], local[16];
        running_digest(actual);
        local_address(req, local);
        if (req->content_len != sizeof(expected) || !receive(req, expected, sizeof(expected)))
            return reject(req, 400, "Expected the ELF SHA-256 digest.");
        if (memcmp(expected, actual, sizeof(expected)) || strcmp(local, net.ip) || !boot_ready())
            return reject(req, 409, "This trial cannot be confirmed.");
        if (boot_confirm()) return reject(req, 500, "Cannot confirm the trial.");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":true}");
    }
#if ADSB_HAS_ETH
    // Confirmation stays available, but a new update must return to the same address.
    if (net.ethernet_pending) return reject(req, 409, "Restart to apply Ethernet settings before updating firmware.");
#endif
    // The initial wired image is valid even when the second slot is blank.
    const esp_partition_t *running = esp_ota_get_running_partition();
    // No operation may select the current slot as a write target.
    const esp_partition_t *other = esp_ota_get_next_update_partition(NULL);
    // Require a stable boot selection before making another change.
    esp_ota_img_states_t state;
    if (boot_locked() || !other || other == running || running != esp_ota_get_boot_partition() ||
        esp_ota_get_state_partition(running, &state) || state != ESP_OTA_IMG_VALID)
        return reject(req, 409, "Firmware change already pending or no usable slot.");
    if (!strcmp(req->uri, "/ota")) {
        if (!reserve_update(net.generation)) return reject(req, 409, "Firmware change pending.");
        // Successful selection advances to RESTART before this reservation is released.
        esp_err_t result = upload(req, other);
        boot_update_cancel();
        return result;
    }
    // ESP-IDF routes by path but retains the query in req->uri. Never infer rollback.
    if (strcmp(req->uri, "/api/ota/rollback")) return reject(req, 400, "Bad Request");
    // Manual rollback invalidates this build rather than starting a fresh trial.
    esp_app_desc_t previous;
    if (esp_ota_get_state_partition(other, &state) || state != ESP_OTA_IMG_VALID ||
        esp_ota_get_partition_description(other, &previous) || !ota_same_project(previous.project_name) ||
        !esp_ota_check_rollback_is_possible()) return reject(req, 409, "No verified previous firmware.");
    if (!reserve_update(net.generation)) return reject(req, 409, "Firmware change pending.");
    if (!acquisition_pause()) {
        boot_update_cancel();
        return reject(req, 409, "Receiver did not stop. Try again.");
    }
    if (esp_ota_mark_app_invalid_rollback()) {
        boot_update_cancel();
        return cancel_update(req, 500, "Cannot restore previous firmware.");
    }
    return restart(req);
}
