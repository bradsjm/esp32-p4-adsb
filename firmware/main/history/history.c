#include "history.h"
#include "network.h"
#include "ota.h"
#include "esp_crc.h"
#include "esp_heap_caps.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// Only the history worker writes these records. HTTP copies one row at a time.
static history_row_t *rows;
// Keep the publication lock out of storage, networking and serialization.
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
// Publish no sequence until the entire initial scan has finished.
static uint32_t newest, invalid;
// Leave SD hardware untouched during management-only recovery.
static const char *state = "starting";
// Never interpret an unsynchronized RTC as verified network time.
static atomic_bool synced;

// Accept UTC only after lwIP has received a time update during this boot.
static void synchronized(struct timeval *now)
{
    synced = true;
}

// Return the oldest physical sequence still retained, or zero for an empty file.
static uint32_t oldest(uint32_t last)
{
    return last > HISTORY_CAPACITY ? last - HISTORY_CAPACITY + 1 : !!last;
}

// Run below capture and forwarding without putting storage waits on their tasks.
static void record(void *unused)
{
    // Do not compete with a trial image or initialize storage during rollback.
    do {
        vTaskDelay(pdMS_TO_TICKS(1000));
    } while (boot_locked());
    // Reserve the mirror only after the receiver has started.
    history_row_t *cache = heap_caps_calloc(HISTORY_CAPACITY, sizeof(*cache), MALLOC_CAP_SPIRAM);
    // Recover ordering and count invalid slots before exposing any records.
    uint32_t last = 0, bad = 0;
    // Keep readable history available even if the free space reserve prevents writes.
    const char *stop = cache ? history_open(cache, &last, &bad) : "memory";
    if (stop && !last) {
        free(cache);
        cache = NULL;
    }
    portENTER_CRITICAL(&lock);
    rows = cache;
    newest = last;
    invalid = bad;
    state = stop ? stop : "recording";
    portEXIT_CRITICAL(&lock);
    // Start the asynchronous time client once, after a station lease exists.
    bool requested = false;
    // Anchor the next interval to the previous deadline rather than SD latency.
    int64_t due = esp_timer_get_time();
    while (!stop && last < UINT32_MAX) {
        if (!requested && network_lease()) {
            // Keep time synchronization independent of sampling and Beast timestamps.
            esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
            config.wait_for_sync = false;
            config.sync_cb = synchronized;
            esp_netif_sntp_init(&config);
            requested = true;
        }
        // Use monotonic time so an NTP step cannot repeat or skip intervals.
        due += 60000000;
        // Include a startup record so short boots and previous restart causes survive.
        history_row_t row = {.seq = last + 1};
        history_sample(&row);
        if (synced) row.utc_s = (uint32_t)time(NULL);
        row.crc = esp_crc32_le(0, (const uint8_t *)&row, offsetof(history_row_t, crc));
        if (!history_append(&row)) {
            stop = "write";
            break;
        }
        portENTER_CRITICAL(&lock);
        rows[last % HISTORY_CAPACITY] = row;
        newest = ++last;
        portEXIT_CRITICAL(&lock);
        // Skip catch-up writes after a long operation or maintenance.
        const int64_t remaining = due - esp_timer_get_time();
        vTaskDelay(pdMS_TO_TICKS(remaining > 0 ? (remaining + 999) / 1000 : 60000));
        while (boot_locked()) vTaskDelay(pdMS_TO_TICKS(1000));
        if (esp_timer_get_time() - due > 1000000) due = esp_timer_get_time();
    }
    portENTER_CRITICAL(&lock);
    state = stop ? stop : "limit";
    portEXIT_CRITICAL(&lock);
    vTaskDelete(NULL);
}

// Failure to start storage must not affect the boot policy.
void history_start(void)
{
    if (xTaskCreatePinnedToCore(record, "history", 8192, NULL, 1, NULL, 0) != pdPASS) {
        portENTER_CRITICAL(&lock);
        state = "memory";
        portEXIT_CRITICAL(&lock);
    }
}

// Publish only the cursor and card state in the once-per-second dashboard poll.
void history_report(cJSON *doc)
{
    // Recovery intentionally runs without the receiver or SD worker.
    if (boot_recovery()) return;
    // Publish card status even when recording is unavailable.
    cJSON *out = cJSON_AddObjectToObject(doc, "history");
    if (!out) return;
    portENTER_CRITICAL(&lock);
    // Copy all publication metadata together.
    const uint32_t last = newest, bad = invalid;
    // All state strings are immutable literals.
    const char *status = state;
    portEXIT_CRITICAL(&lock);
    cJSON_AddStringToObject(out, "state", status);
    cJSON_AddNumberToObject(out, "first", oldest(last));
    cJSON_AddNumberToObject(out, "last", last);
    cJSON_AddNumberToObject(out, "invalid", bad);
}

// Accept only positive decimal sequence numbers without truncation or wrap.
static uint32_t number(const char **cursor)
{
    // Reject overflow before converting to the stored width.
    uint64_t value = 0;
    while (**cursor >= '0' && **cursor <= '9') {
        value = value * 10 + (**cursor - '0');
        ++*cursor;
        if (value > UINT32_MAX) return 0;
    }
    return value;
}

// Serve at most one hour per request so the serialized HTTP service can still progress.
esp_err_t history_csv(httpd_req_t *req)
{
    // Require an explicit inclusive range to pin a multi-page export.
    const char *cursor = strchr(req->uri, '?');
    if (!cursor || strncmp(cursor, "?first=", 7)) return reject(req, 400, "Specify first and last sequence numbers.");
    cursor += 7;
    // Bound the size before allocating a response.
    const uint32_t first = number(&cursor);
    if (!first || strncmp(cursor, "&last=", 6)) return reject(req, 400, "Check the sequence range.");
    cursor += 6;
    // Reject trailing arguments rather than silently changing the window.
    const uint32_t last = number(&cursor);
    if (*cursor || last < first || last - first >= 60) return reject(req, 400, "Request 1 to 60 records.");
    // Allow ten digits and a separator per word, plus signed RSSI and the header.
    static const char header[] = "seq,utc_s,boot_id,uptime_s,interval_s,reset,restart,radio,health,wifi,feed,rssi_dbm,gain_tenth_db,sps,mean_us,peak_us,blocks,frames,df17_18,dropped,gaps,usb_errors,overruns,usb_disconnects,wifi_disconnects,connections,sent,lost,gain_changes,gain_faults,heap_min\n";
    // Use external memory instead of the server stack or the internal DMA heap.
    char *body = heap_caps_malloc(sizeof(header) + (last - first + 1) * 352, MALLOC_CAP_SPIRAM);
    if (!body) return reject(req, 500, "Not enough memory for history.");
    memcpy(body, header, sizeof(header));
    // Append only validated slots. Sequence gaps identify damaged records.
    char *p = body + sizeof(header) - 1;
    // Stop by count rather than incrementing past UINT32_MAX.
    for (uint32_t i = 0; i <= last - first; ++i) {
        // Never send the newer occupant of an overwritten slot.
        const uint32_t seq = first + i;
        portENTER_CRITICAL(&lock);
        if (seq < oldest(newest) || last > newest) {
            portEXIT_CRITICAL(&lock);
            free(body);
            return reject(req, 409, "History changed. Refresh the receiver status and try again.");
        }
        // Release the lock before formatting or sending data.
        const history_row_t row = rows[(seq - 1) % HISTORY_CAPACITY];
        portEXIT_CRITICAL(&lock);
        if (row.seq != seq) continue;
        // The layout contains only 32-bit words. Exclude the on-card checksum.
        uint32_t fields[offsetof(history_row_t, crc) / sizeof(uint32_t)];
        memcpy(fields, &row, sizeof(fields));
        // Preserve negative signal strength in the numeric CSV.
        for (size_t j = 0; j < sizeof(fields)/sizeof(*fields); ++j) {
            if (j) *p++ = ',';
            if (j == offsetof(history_row_t, rssi_dbm)/4) p += sprintf(p, "%ld", (long)(int32_t)fields[j]);
            else p += sprintf(p, "%lu", (unsigned long)fields[j]);
        }
        *p++ = '\n';
    }
    httpd_resp_set_type(req, "text/csv");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    // Send one bounded buffer with no lock held.
    const esp_err_t err = httpd_resp_send(req, body, p - body);
    free(body);
    return err;
}
