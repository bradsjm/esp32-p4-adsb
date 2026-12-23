// Keep all socket operations on a low-priority task, outside the decoder.
#include "feed.h"
#include "health.h"
#include "ota.h"
#include "beast.h"
#include <errno.h>
#include <fcntl.h>
#include "network.h"
#include <string.h>
#include <stdatomic.h>
#include <unistd.h>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"

// Store one complete record with its monotonic arrival time.
typedef struct {
    // Bound the time spent waiting for the socket.
    int64_t queued;
    // Include the marker and all duplicated bytes.
    uint8_t size;
    // Own the message independently of the decoder callback.
    uint8_t data[BEAST_MAX];
} record_t;

// Retain one whole second of Beast queue observations for the five-minute window.
typedef struct {
    // Identify the absolute whole second so stale slots never contribute.
    uint32_t second;
    // Count records dropped at the one-second expiry limit in this second.
    uint32_t expired;
    // Count records whose final byte the socket accepted in this second.
    uint32_t sent;
    // Retain the largest queue-to-socket delay in whole milliseconds.
    uint32_t delay_ms;
    // Retain the largest FIFO occupancy observed in this second.
    uint32_t peak;
} window_bucket_t;

// Keep enough one-second slots to cover the recent five minutes.
enum { WINDOW_SECONDS = 300 };

// Limit the critical section to one record or an index reset.
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
// Use a bounded FIFO with oldest-first eviction.
static record_t fifo[512];
// Keep the recent five-minute diagnostics in bounded whole-second buckets.
static window_bucket_t window[WINDOW_SECONDS];
// Protect both cursors with the same lock because either task can evict.
static unsigned head, count, peak;
// Identify the stream allowed to enqueue new frames.
static atomic_uint epoch = 1, connected, sent, connections, attempts;
// Partition losses by the boundary that discarded the record.
static atomic_uint unavailable, expired, overflow, retired, unsent;
// Keep the last stream exit after reconnection so slow polls can diagnose it.
static struct departure {
    // Identify the observed boundary rather than guessing why the peer disappeared.
    const char *cause;
    // Preserve socket errno before close or another network call.
    int error;
    // Correlate the event with this boot's station observations.
    unsigned uptime;
} departure;

// Publish all fields together without holding the FIFO lock across a system call.
static void departed(const char *cause, int error)
{
    // Use the same uptime units as the management API.
    const unsigned now = esp_timer_get_time() / 1000000;
    portENTER_CRITICAL(&lock);
    departure = (struct departure){cause, error, now};
    portEXIT_CRITICAL(&lock);
}

// Select the bucket for an absolute second while the caller holds the lock.
static window_bucket_t *window_bucket(uint32_t second)
{
    // Reset only a slot that belongs to an older second.
    window_bucket_t *slot = &window[second % WINDOW_SECONDS];
    if (slot->second != second) *slot = (window_bucket_t){.second = second};
    return slot;
}

// Fold a monotonic microsecond reading into the bounded second bucket.
static window_bucket_t *window_slot(int64_t now_us)
{
    return window_bucket((uint32_t)(now_us / 1000000));
}

// Convert a positive monotonic wait to whole milliseconds without wrapping.
static uint32_t elapsed_ms(int64_t wait_us)
{
    if (wait_us <= 0) return 0;
    // Report the completed whole milliseconds so a threshold claim stays true.
    const int64_t ms = wait_us / 1000;
    return ms > UINT32_MAX ? UINT32_MAX : (uint32_t)ms;
}
// Capture and configuration transitions retire the socket independently.
static atomic_bool active, enabled;
// Initialize once before the HTTP server starts.
static bool available;
// Copy the endpoint under the FIFO lock, never during a socket call.
static feed_config_t config;
// Only the management task reads and updates the boot settings after startup.
static feed_config_t saved;
// Do not report a guessed boot state after a storage failure.
static bool saved_known;

// Drop whole records from the old stream and stop accepting new records.
static void offline(void)
{
    connected = 0;
    if (!++epoch) epoch++;
    retired += count;
    head = count = 0;
}

// Retire the socket even when no more USB callbacks will arrive.
void feed_reset(void)
{
    portENTER_CRITICAL(&lock);
    active = false;
    offline();
    portEXIT_CRITICAL(&lock);
}

// Decoder serialization prevents this from racing a capture reset.
void feed_active(void) { active = true; }

// Sample the identity before the lease to avoid accepting an old token as new.
unsigned feed_session(void)
{
    // Recheck against the current epoch when the decoder emits the frame.
    const unsigned token = epoch, lease = connected;
    return lease && lease == network_lease() ? token : 0;
}

// Encode outside the lock and never wait for network capacity.
void feed_submit(const uint8_t *msg, size_t length, uint64_t ticks, uint8_t signal, unsigned generation)
{
    if (!enabled) return;
    // Reject frames observed before connection or during a lease transition.
    const unsigned lease = network_lease();
    if (!generation || generation != epoch || !lease || connected != lease) { unavailable++; return; }
    // Keep the temporary bytes on the producer's stack.
    record_t r = {.queued = esp_timer_get_time()};
    r.size = beast_encode(r.data, msg, length, ticks, signal);
    // Convert the enqueue time outside the critical section.
    const uint32_t queued_s = (uint32_t)(r.queued / 1000000);
    portENTER_CRITICAL(&lock);
    if (lease != network_lease() || connected != lease || generation != epoch || !r.size) unavailable++;
    else {
        if (count == 512) { head++; count--; overflow++; }
        fifo[(head + count) % 512] = r;
        if (++count > peak) peak = count;
        // Refresh the rolling queue-depth peak for the current second.
        window_bucket_t *slot = window_bucket(queued_s);
        if (count > slot->peak) slot->peak = count;
    }
    portEXIT_CRITICAL(&lock);
}

// Bound the record index separately because Mode A/C can fill it before the byte buffer.
enum { BATCH_RECORDS = 256 };

// Copy a batch without removing records that are still eligible for eviction.
static unsigned stage(uint8_t *data, uint16_t *ends, int64_t *queued, unsigned clock)
{
    // The head must stay unchanged until the batch is claimed for send.
    unsigned first = 0, records = 0, used = 0;
    while (records < BATCH_RECORDS && used + BEAST_MAX <= 4096) {
        // Copy only one record per lock acquisition.
        record_t r;
        portENTER_CRITICAL(&lock);
        if (!records) first = head;
        if (head != first || count <= records || clock != epoch) {
            portEXIT_CRITICAL(&lock);
            break;
        }
        r = fifo[(first + records) % 512];
        portEXIT_CRITICAL(&lock);
        if (!records) {
            // Check expiry once on the oldest record, which bounds the rest.
            const int64_t now = esp_timer_get_time();
            if (now - r.queued >= 1000000) {
                portENTER_CRITICAL(&lock);
                if (head == first && count && clock == epoch) {
                    head++;
                    count--;
                    expired++;
                    // Count the drop in the rolling five-minute expiry window.
                    window_slot(now)->expired++;
                }
                portEXIT_CRITICAL(&lock);
                continue;
            }
        }
        memcpy(data + used, r.data, r.size);
        used += r.size;
        // Keep the original enqueue time for end-to-end delay measurement.
        queued[records] = r.queued;
        ends[records++] = used;
    }
    portENTER_CRITICAL(&lock);
    if (head == first && clock == epoch) { head += records; count -= records; }
    else records = 0;
    portEXIT_CRITICAL(&lock);
    return records;
}

// Put untouched records back and merge accepted delays into the rolling window.
static void restore(unsigned records, unsigned clock, unsigned accepted, uint32_t delay, int64_t now_us)
{
    portENTER_CRITICAL(&lock);
    // Only the oldest slots could have been reused during the system call.
    const unsigned free_slots = clock == epoch ? 512 - count : 0;
    if (records > free_slots) {
        if (clock == epoch) overflow += records - free_slots;
        else retired += records;
        records = free_slots;
    }
    head -= records;
    count += records;
    if (count > peak) peak = count;
    // Update the rolling peak and completed-delay maximum under the same lock.
    if (records || accepted) {
        // Select the bucket for the completion time, not the queue removal time.
        window_bucket_t *slot = window_slot(now_us);
        if (count > slot->peak) slot->peak = count;
        slot->sent += accepted;
        if (delay > slot->delay_ms) slot->delay_ms = delay;
    }
    portEXIT_CRITICAL(&lock);
}

// Bound connection establishment without blocking the decoder or Wi-Fi task.
static bool dial(int fd, const struct sockaddr_in *destination)
{
    // Enable TCP liveness checks even during long gaps between aircraft.
    int enable = 1;
    if (fcntl(fd, F_SETFL, O_NONBLOCK) < 0 ||
        setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &enable, sizeof(enable))) return false;
    if (!connect(fd, (const struct sockaddr *)destination, sizeof(*destination))) return true;
    if (errno != EINPROGRESS) return false;
    // Wait for write readiness and verify the asynchronous result.
    fd_set writable;
    FD_ZERO(&writable);
    FD_SET(fd, &writable);
    // Limit each connection attempt to two seconds.
    struct timeval timeout = {.tv_sec = 2};
    // A refused connection can also become writable.
    int error = 0;
    // Pass the socket error size to lwIP.
    socklen_t size = sizeof(error);
    return select(fd + 1, NULL, &writable, NULL, &timeout) > 0 &&
           !getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size) && !error;
}

// Stop on a remote close, route change or capture reset, even during RF silence.
static bool current(int fd, unsigned lease, unsigned clock)
{
    if (epoch != clock || network_lease() != lease) {
        departed(epoch != clock ? "session" : "lease", 0);
        return false;
    }
    // Consume any peer control bytes without feeding them back into the receiver.
    uint8_t input[64];
    // A nonblocking read distinguishes EOF from an idle listener.
    const int n = recv(fd, input, sizeof(input), 0);
    if (n > 0 || (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))) return true;
    departed(n ? "receive" : "peer_closed", n ? errno : 0);
    return false;
}

// Batch fresh records and retain the exact offset of any partial write.
static void stream(int fd, unsigned lease, unsigned clock)
{
    // Only the socket owner can access this staging buffer.
    static uint8_t data[4096];
    // Track each record boundary across partial writes.
    static uint16_t ends[BATCH_RECORDS];
    // Keep each staged record's enqueue time for delay measurement.
    static int64_t stamps[BATCH_RECORDS];
    // Retain only the unfinished suffix of a single in-flight record.
    unsigned offset = 0, remaining = 0;
    // Preserve the original enqueue time of the partially written record.
    int64_t inflight = 0;
    // Preserve the original deadline while blocked or finishing a record.
    int64_t deadline = 0;
    while (current(fd, lease, clock)) {
        progress_bus.events[SENDER_TICK]++;
        // Coalesce fresh arrivals unless a record is already in progress.
        if (!remaining && !deadline) vTaskDelay(pdMS_TO_TICKS(10));
        // Check for a stall before claiming more records.
        const int64_t now = esp_timer_get_time();
        if (deadline && now >= deadline) { departed("deadline", 0); break; }
        // The suffix remains in the staging buffer until fully transmitted.
        const unsigned records = remaining ? 1 : stage(data, ends, stamps, clock);
        if (!records) { if (deadline) vTaskDelay(pdMS_TO_TICKS(5)); continue; }
        // Continue the current record with its original enqueue time.
        if (remaining) {
            ends[0] = offset + remaining;
            stamps[0] = inflight;
        }
        if (clock != epoch || lease != network_lease()) {
            departed(clock != epoch ? "session" : "lease", 0);
            // A partial record has already started transmission, unlike a fresh batch.
            if (remaining) unsent++;
            else retired += records;
            return;
        }
        if (!deadline) deadline = now + 2000000;
        // Count a record only after the socket accepts its final byte.
        const int n = send(fd, data + offset, ends[records-1] - offset, 0);
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (!remaining) restore(records, clock, 0, 0, now);
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }
        if (n <= 0) {
            departed("send", n < 0 ? errno : 0);
            unsent += records;
            return;
        }
        // Read the acceptance time after the socket accepts the bytes.
        const int64_t done = esp_timer_get_time();
        offset += n;
        // Return every untouched record to the same FIFO eviction order.
        unsigned complete = 0;
        while (complete < records && ends[complete] <= offset) complete++;
        sent += complete;
        if (complete) progress_bus.events[SENT_RECORD] += complete;
        // Measure the longest wait among records completed by this send.
        uint32_t delayed = 0;
        for (unsigned i = 0; i < complete; i++) {
            const uint32_t took = elapsed_ms(done - stamps[i]);
            if (took > delayed) delayed = took;
        }
        if (complete && ends[complete-1] == offset) {
            remaining = offset = 0;
            deadline = 0;
        } else {
            remaining = ends[complete] - offset;
            // Preserve the in-progress record's original enqueue time.
            if (remaining) inflight = stamps[complete];
        }
        restore(records - complete - (remaining != 0), clock, complete, delayed, done);
    }
    if (remaining) unsent++;
}

// Retry independently of the station and USB capture tasks.
static void sender(void *arg)
{
    (void)arg;
    // Back off only after TCP failures on an otherwise usable link.
    unsigned retry = 1;
    for (;;) {
        // Bind each connection to a confirmed lease and a single endpoint.
        progress_bus.events[SENDER_TICK]++;
        const unsigned lease = network_lease();
        if (!lease || !enabled || !active || boot_locked()) {
            retry = 1;
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        portENTER_CRITICAL(&lock);
        // Never let a concurrent configuration change retarget an open socket.
        const feed_config_t target = config;
        // This token expires on disconnect, reconfiguration or capture loss.
        const unsigned clock = epoch;
        portEXIT_CRITICAL(&lock);
        // Construct a private destination from the validated snapshot.
        struct sockaddr_in destination = {.sin_family = AF_INET, .sin_port = htons(target.port)};
        if (!target.enabled || !active || inet_pton(AF_INET, target.host, &destination.sin_addr) != 1 ||
            clock != epoch || lease != network_lease()) continue;
        progress_bus.events[SENDER_TICK]++;
        attempts++;
        // Only a normal socket retirement advances the expected retry generation.
        unsigned wait_epoch = clock;
        // Release the descriptor on every exit, including refused connections.
        const int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (fd >= 0) {
            if (dial(fd, &destination)) {
                // Measure stability after the handshake rather than during retries.
                const int64_t start = esp_timer_get_time();
                portENTER_CRITICAL(&lock);
                if (clock == epoch && lease == network_lease()) { connected = lease; connections++; }
                portEXIT_CRITICAL(&lock);
                stream(fd, lease, clock);
                portENTER_CRITICAL(&lock);
                if (clock == epoch) { offline(); wait_epoch = epoch; }
                portEXIT_CRITICAL(&lock);
                if (esp_timer_get_time() - start >= 30000000) retry = 1;
            }
            close(fd);
        }
        // Stop a long retry delay promptly if management or the receiver changes.
        for (unsigned i = 0; i < retry * 10 && epoch == wait_epoch && lease == network_lease(); i++) {
            progress_bus.events[SENDER_TICK]++;
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        retry = epoch != wait_epoch || lease != network_lease() ? 1 : retry < 16 ? retry * 2 : 30;
    }
}

// Persist before making a new destination visible to the socket owner.
esp_err_t feed_configure(const feed_config_t *next, bool persist)
{
    if (!available) return ESP_ERR_INVALID_STATE;
    if (!feed_config_valid(next)) return ESP_ERR_INVALID_ARG;
    // Keep temporary changes out of NVS.
    esp_err_t err = ESP_OK;
    if (persist) {
        err = feed_config_save(next);
        saved_known = !err;
        if (!err) saved = *next;
        else if (next->enabled) return err;
    }
    // Stop the live stream on a valid disable request even if the save failed.
    portENTER_CRITICAL(&lock);
    if (!err) config = *next;
    config.enabled = next->enabled;
    enabled = config.enabled;
    offline();
    portEXIT_CRITICAL(&lock);
    return err;
}

// Keep a missing or unreadable configuration from starting a connection.
void feed_start(void)
{
    // A bad record must not prevent the user from saving a replacement.
    saved_known = feed_config_load(&config) == ESP_OK;
    saved = config;
    enabled = config.enabled;
    available = xTaskCreatePinnedToCore(sender, "beast", 4096, NULL, 3, NULL, 0) == pdPASS;
    progress_bus.sender = available;
}

// Copy forwarding totals without taking the queue lock or formatting JSON.
feed_stats_t feed_snapshot(void)
{
    // Load each atomic total and sum the same loss boundaries as feed_report.
    return (feed_stats_t){
        .enabled = enabled,
        .connections = connections,
        .sent = sent,
        .lost = unavailable + expired + overflow + retired + unsent,
    };
}

// Report local socket acceptance separately from remote decoding.
void feed_report(cJSON *doc)
{
    // Allocate JSON outside the short producer lock.
    cJSON *out = cJSON_AddObjectToObject(doc, "beast");
    if (!out) return;
    // Sample the current whole second for the rolling five-minute summary.
    const uint32_t second = (uint32_t)(esp_timer_get_time() / 1000000);
    portENTER_CRITICAL(&lock);
    // Snapshot queue occupancy and configuration together.
    const unsigned queued = count, high = peak;
    // Copy the last socket boundary before formatting any fields.
    const struct departure end = departure;
    // The web service is the only configuration writer.
    const feed_config_t cfg = config;
    // Fold only buckets that still match their retained absolute second.
    uint32_t recent_peak = 0, expired_recent = 0, delayed = 0;
    // Distinguish no completed send from a zero-millisecond delay.
    bool has_delay = false;
    for (unsigned age = 0; age < WINDOW_SECONDS; age++) {
        const uint32_t at = second - age;
        const window_bucket_t seen = window[at % WINDOW_SECONDS];
        if (seen.second != at) continue;
        expired_recent += seen.expired;
        if (seen.peak > recent_peak) recent_peak = seen.peak;
        if (seen.sent) {
            has_delay = true;
            if (seen.delay_ms > delayed) delayed = seen.delay_ms;
        }
    }
    // Include the current occupancy even when no new record has arrived.
    if (queued > recent_peak) recent_peak = queued;
    portEXIT_CRITICAL(&lock);
    if (saved_known) {
        // Report the authorized destination separately from the active socket.
        cJSON *boot = cJSON_AddObjectToObject(out, "saved");
        if (boot) {
            cJSON_AddStringToObject(boot, "host", saved.host);
            cJSON_AddNumberToObject(boot, "port", saved.port);
            cJSON_AddBoolToObject(boot, "enabled", saved.enabled);
        }
    } else cJSON_AddNullToObject(out, "saved");
    cJSON_AddBoolToObject(out, "available", available);
    cJSON_AddStringToObject(out, "host", cfg.host);
    cJSON_AddNumberToObject(out, "port", cfg.port);
    cJSON_AddBoolToObject(out, "enabled", cfg.enabled);
    cJSON_AddBoolToObject(out, "connected", feed_session() != 0);
    cJSON_AddNumberToObject(out, "attempts", attempts);
    cJSON_AddNumberToObject(out, "connections", connections);
    cJSON_AddNumberToObject(out, "sent", sent);
    // Derive the existing total from the exact values in this response.
    const unsigned offline_count = unavailable, stale = expired, full = overflow, flushed = retired, failed = unsent;
    cJSON_AddNumberToObject(out, "lost", offline_count + stale + full + flushed + failed);
    cJSON_AddNumberToObject(out, "lost_unavailable", offline_count);
    cJSON_AddNumberToObject(out, "lost_expired", stale);
    cJSON_AddNumberToObject(out, "lost_overflow", full);
    cJSON_AddNumberToObject(out, "lost_retired", flushed);
    cJSON_AddNumberToObject(out, "lost_unsent", failed);
    if (end.cause) {
        cJSON_AddStringToObject(out, "last_exit", end.cause);
        cJSON_AddNumberToObject(out, "exit_errno", end.error);
        cJSON_AddNumberToObject(out, "exit_uptime_s", end.uptime);
    }
    cJSON_AddNumberToObject(out, "queued", queued);
    cJSON_AddNumberToObject(out, "peak", high);
    // Report recent delivery timing and queue behavior separately from boot totals.
    if (has_delay) cJSON_AddNumberToObject(out, "delay_ms", delayed);
    else cJSON_AddNullToObject(out, "delay_ms");
    cJSON_AddNumberToObject(out, "peak_5m", recent_peak);
    cJSON_AddNumberToObject(out, "expired_5m", expired_recent);
}
