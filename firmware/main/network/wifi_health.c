#include "wifi_health.h"
#include "esp_timer.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "ping/ping_sock.h"
#include "freertos/FreeRTOS.h"
#include <stdint.h>
#include <string.h>

// Keep every rolling window and ping session bounded in memory and time.
enum {
    WINDOW_US = 300000000,          // Rolling health window length in microseconds.
    PING_INTERVAL_US = 5000000,     // Delay between gateway probes in microseconds.
    PING_TIMEOUT_MS = 2000,         // Maximum wait for one echo reply in milliseconds.
    PING_IDLE_COOLDOWN_US = 1500000, // Wait for an idle deleted ping task to exit in microseconds.
    PING_BUSY_COOLDOWN_US = 3500000, // Wait for a probing deleted ping task to exit in microseconds.
    PING_SAMPLES = 72,              // Completed probes retained for the rolling window.
    PING_MAILBOX = 8,               // Completed probe results waiting for the manager.
    DISCONNECT_SAMPLES = 128,       // Disconnect timestamps retained for the rolling window.
    RSSI_SECONDS = 300,             // One-second RSSI buckets retained for the rolling window.
    PING_STACK_SIZE = 3072,         // Ping task stack size in bytes.
    PING_TASK_PRIO = 2,             // Keep gateway probes below network management.
};

// One completed probe result with its monotonic completion time.
typedef struct {
    int64_t at;             // Completion time from esp_timer_get_time().
    uint32_t latency_ms;    // Measured reply time in milliseconds.
    bool reply;             // True for an echo reply, false for a timeout.
} ping_sample_t;

// Copy the diagnostics fields together without holding a lock across JSON.
typedef struct {
    unsigned lease;             // Verified lease generation for the per-lease fields.
    bool connected;             // True when connected_s is valid.
    uint32_t connected_s;       // Seconds since the verified lease was observed.
    uint32_t disconnects_5m;    // Recent non-staged, non-roaming disconnect count.
    bool has_rssi;              // True when rssi_min and rssi_max have samples.
    int rssi_min, rssi_max;     // RSSI range in dBm over the rolling window.
    uint32_t probes, replies;   // Completed probes and successful replies in the window.
    bool has_latency, has_jitter, has_loss; // Validity flags for optional measurements.
    double latency_ms, jitter_ms, loss_pct; // Rolling mean latency, jitter and loss.
    bool weak;                  // True after sustained weak signal readings.
} health_snapshot_t;

// Protect ping callbacks and the published summary from other tasks.
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
// Active asynchronous ping session and its generation token.
static esp_ping_handle_t ping_handle;
static unsigned ping_active_seq, ping_seq;
static unsigned ping_lease;
static uint32_t ping_gateway;
static bool ping_inflight;
// Completed probe results wait here for the manager task.
static ping_sample_t mailbox[PING_MAILBOX];
static unsigned mailbox_head, mailbox_count;
// The last coherent summary for HTTP requests.
static health_snapshot_t published;

// The manager task owns these per-lease measurements.
static unsigned tracked_lease;
static int64_t connected_since;
static uint32_t rssi_second[RSSI_SECONDS];
static int8_t rssi_low[RSSI_SECONDS], rssi_high[RSSI_SECONDS];
static unsigned weak_token;
static int64_t weak_last, weak_since, critical_since;
static float weak_average;
static bool weak_active;
static ping_sample_t samples[PING_SAMPLES];
static unsigned sample_head, sample_count;
static int64_t next_probe_at, session_retry_at;
static int64_t disconnect_times[DISCONNECT_SAMPLES];
static unsigned disconnect_head, disconnect_count;
static unsigned seen_disconnects, seen_roam_successes, seen_roam_failures;
static bool seen_stage;
static int64_t exclude_disconnects_until;

// Accept only a verified lease that matches the snapshot generation.
static unsigned verified_lease(const network_t *net)
{
    // Read the verified token before checking the snapshot generation.
    const unsigned lease = network_lease();
    return net && lease && net->generation == lease && net->ip[0] && !net->stage ? lease : 0;
}

// Reset the RSSI window and sustained weak-signal evidence for a new lease.
static void reset_signal(void)
{
    memset(rssi_second, 0, sizeof(rssi_second));
    weak_token = 0;
    weak_last = weak_since = critical_since = 0;
    weak_average = 0;
    weak_active = false;
}

// Reset completed probes and the next probe deadline for a new lease.
static void reset_ping_window(void)
{
    sample_head = sample_count = 0;
    next_probe_at = 0;
}

// Record one probe completion only when it belongs to the active session.
static void finish_probe(esp_ping_handle_t hdl, void *args, bool reply, uint32_t latency, bool record)
{
    // Timestamp the callback completion and recover its session token.
    const int64_t now = esp_timer_get_time();
    const uintptr_t seq = (uintptr_t)args;
    portENTER_CRITICAL(&lock);
    if (hdl == ping_handle && seq == ping_active_seq && ping_inflight) {
        ping_inflight = false;
        if (record && mailbox_count < PING_MAILBOX) {
            mailbox[(mailbox_head + mailbox_count) % PING_MAILBOX] = (ping_sample_t){now, latency, reply};
            mailbox_count++;
        }
    }
    portEXIT_CRITICAL(&lock);
}

// Publish a successful reply with its measured round-trip time.
static void ping_success(esp_ping_handle_t hdl, void *args)
{
    // Default to zero when the profile read is unavailable.
    uint32_t latency = 0;
    esp_ping_get_profile(hdl, ESP_PING_PROF_TIMEGAP, &latency, sizeof(latency));
    finish_probe(hdl, args, true, latency, true);
}

// Distinguish a failed send from a sent probe that received no reply.
static void ping_timeout(esp_ping_handle_t hdl, void *args)
{
    // The batch request count shows whether the echo request left the socket.
    uint32_t sent = 0;
    esp_ping_get_profile(hdl, ESP_PING_PROF_REQUEST, &sent, sizeof(sent));
    finish_probe(hdl, args, false, 0, sent > 0);
}

// Release the in-flight slot when a batch ends without a result callback.
static void ping_end(esp_ping_handle_t hdl, void *args)
{
    // Match the session token so a stale task cannot clear a new probe.
    const uintptr_t seq = (uintptr_t)args;
    portENTER_CRITICAL(&lock);
    if (hdl == ping_handle && seq == ping_active_seq) ping_inflight = false;
    portEXIT_CRITICAL(&lock);
}

// Stop the current session and wait for its task to exit before reuse.
static void stop_ping(int64_t now)
{
    // Capture the handle and probe state before clearing shared callback state.
    esp_ping_handle_t hdl;
    bool inflight;
    portENTER_CRITICAL(&lock);
    hdl = ping_handle;
    inflight = ping_inflight;
    ping_handle = NULL;
    ping_active_seq = 0;
    ping_lease = 0;
    ping_gateway = 0;
    ping_inflight = false;
    mailbox_head = mailbox_count = 0;
    portEXIT_CRITICAL(&lock);
    if (!hdl) return;
    esp_ping_stop(hdl);
    esp_ping_delete_session(hdl);
    session_retry_at = now + (inflight ? PING_BUSY_COOLDOWN_US : PING_IDLE_COOLDOWN_US);
}

// Move completed callbacks into the manager-owned sample window.
static void drain_mailbox(void)
{
    for (;;) {
        // Copy one result before updating the shared mailbox.
        ping_sample_t sample;
        portENTER_CRITICAL(&lock);
        if (!mailbox_count) {
            portEXIT_CRITICAL(&lock);
            return;
        }
        sample = mailbox[mailbox_head];
        mailbox_head = (mailbox_head + 1) % PING_MAILBOX;
        mailbox_count--;
        portEXIT_CRITICAL(&lock);
        if (sample_count == PING_SAMPLES) {
            sample_head = (sample_head + 1) % PING_SAMPLES;
            sample_count--;
        }
        samples[(sample_head + sample_count) % PING_SAMPLES] = sample;
        sample_count++;
    }
}

// Drop completed probes outside the rolling five-minute window.
static void prune_samples(int64_t now)
{
    while (sample_count) {
        // Check the oldest retained probe against the window boundary.
        const ping_sample_t *sample = &samples[sample_head];
        if (now - sample->at <= WINDOW_US) return;
        sample_head = (sample_head + 1) % PING_SAMPLES;
        sample_count--;
    }
}

// Drop disconnect events outside the rolling five-minute window.
static void prune_disconnects(int64_t now)
{
    while (disconnect_count && now - disconnect_times[disconnect_head] > WINDOW_US) {
        disconnect_head = (disconnect_head + 1) % DISCONNECT_SAMPLES;
        disconnect_count--;
    }
}

// Add one or more recent disconnect events with bounded storage.
static void add_disconnects(int64_t now, unsigned events)
{
    // Saturation keeps the loop and the stored count bounded.
    if (events > DISCONNECT_SAMPLES) events = DISCONNECT_SAMPLES;
    while (events--) {
        if (disconnect_count == DISCONNECT_SAMPLES) {
            disconnect_head = (disconnect_head + 1) % DISCONNECT_SAMPLES;
            disconnect_count--;
        }
        disconnect_times[(disconnect_head + disconnect_count) % DISCONNECT_SAMPLES] = now;
        disconnect_count++;
    }
}

// Keep the minimum and maximum RSSI for the current second.
static void sample_rssi(int64_t now, int rssi)
{
    // Use one bucket per second so the rolling window needs no timestamps per sample.
    const uint32_t second = (uint32_t)(now / 1000000);
    // Select the bucket for the current second.
    const unsigned slot = second % RSSI_SECONDS;
    if (rssi_second[slot] != second + 1) {
        rssi_second[slot] = second + 1;
        rssi_low[slot] = (int8_t)rssi;
        rssi_high[slot] = (int8_t)rssi;
    } else {
        if (rssi < rssi_low[slot]) rssi_low[slot] = (int8_t)rssi;
        if (rssi > rssi_high[slot]) rssi_high[slot] = (int8_t)rssi;
    }
}

// Find the RSSI range for the last five minutes of this lease.
static bool rssi_bounds(int64_t now, int *low, int *high)
{
    // Read the current second once for all buckets.
    const uint32_t second = (uint32_t)(now / 1000000);
    // Track whether any bucket belongs to the rolling window.
    bool found = false;
    for (unsigned i = 0; i < RSSI_SECONDS; i++) {
        // Skip empty buckets and buckets older than the window.
        const uint32_t tag = rssi_second[i];
        if (!tag) continue;
        // Remove the empty-bucket offset before comparing seconds.
        const uint32_t stored = tag - 1;
        if (stored > second || second - stored >= RSSI_SECONDS) continue;
        if (!found) {
            *low = rssi_low[i];
            *high = rssi_high[i];
            found = true;
        } else {
            if (rssi_low[i] < *low) *low = rssi_low[i];
            if (rssi_high[i] > *high) *high = rssi_high[i];
        }
    }
    return found;
}

// Require sustained weak readings on one verified lease, matching roaming limits.
static void update_weak(int64_t now, unsigned token, bool have_rssi, int rssi)
{
    if (!token || !have_rssi) {
        weak_since = critical_since = 0;
        weak_active = false;
        return;
    }
    if (weak_token != token || now - weak_last > 2000000) {
        weak_token = token;
        weak_average = rssi;
        weak_since = critical_since = 0;
    }
    weak_last = now;
    weak_average += (rssi - weak_average) / 4;
    if (weak_average >= -75 || rssi >= -75) weak_since = 0;
    else if (!weak_since) weak_since = now;
    if (weak_average >= -82 || rssi >= -82) critical_since = 0;
    else if (!critical_since) critical_since = now;
    weak_active = (critical_since && now - critical_since >= 5000000) ||
        (weak_since && now - weak_since >= 15000000);
}

// Read the gateway and interface index from the default station netif.
static bool station_gateway(uint32_t *gateway, uint32_t *interface)
{
    // Use the default station interface created by the Wi-Fi backend.
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (!sta) return false;
    // Require both the station address and a gateway address.
    esp_netif_ip_info_t info = {0};
    if (esp_netif_get_ip_info(sta, &info) || !info.ip.addr || !info.gw.addr) return false;
    *gateway = info.gw.addr;
    // Bind the ping socket to the station when the stack provides an index.
    const int index = esp_netif_get_netif_impl_index(sta);
    *interface = index > 0 ? (uint32_t)index : 0;
    return true;
}

// Reserve the in-flight slot before starting one asynchronous probe.
static bool begin_probe(esp_ping_handle_t hdl)
{
    // Set the slot only while this session is still active.
    bool start = false;
    portENTER_CRITICAL(&lock);
    if (ping_handle == hdl && !ping_inflight) {
        ping_inflight = true;
        start = true;
    }
    portEXIT_CRITICAL(&lock);
    return start;
}

// Create one bounded ping session for the current lease and gateway.
static esp_ping_handle_t create_ping_session(unsigned lease, uint32_t gateway, uint32_t interface, int64_t now)
{
    // Build an IPv4 target from the station gateway in network byte order.
    ip_addr_t target;
    memset(&target, 0, sizeof(target));
    ip_addr_set_ip4_u32_val(target, gateway);
    // One probe per start keeps the task lifetime and callbacks bounded.
    const esp_ping_config_t config = {
        .count = 1,
        .interval_ms = 0,
        .timeout_ms = PING_TIMEOUT_MS,
        .data_size = 16,
        .tos = 0,
        .ttl = 64,
        .target_addr = target,
        .task_stack_size = PING_STACK_SIZE,
        .task_prio = PING_TASK_PRIO,
        .interface = interface,
    };
    // Use a unique token so stale callbacks cannot match a new session.
    unsigned seq = ++ping_seq;
    if (!seq) seq = ++ping_seq;
    const esp_ping_callbacks_t callbacks = {
        .cb_args = (void *)(uintptr_t)seq,
        .on_ping_success = ping_success,
        .on_ping_timeout = ping_timeout,
        .on_ping_end = ping_end,
    };
    // Keep the handle local until the session exists.
    esp_ping_handle_t hdl = NULL;
    if (esp_ping_new_session(&config, &callbacks, &hdl) || !hdl) return NULL;
    portENTER_CRITICAL(&lock);
    ping_handle = hdl;
    ping_active_seq = seq;
    ping_lease = lease;
    ping_gateway = gateway;
    ping_inflight = false;
    mailbox_head = mailbox_count = 0;
    portEXIT_CRITICAL(&lock);
    next_probe_at = now;
    return hdl;
}

// Advance probes, rolling windows and the published health summary.
void wifi_health_tick(void)
{
    // Read monotonic time once for all window boundaries.
    const int64_t now = esp_timer_get_time();
    // Read one coherent snapshot and its verified lease generation.
    const network_t net = network_status();
    const unsigned token = verified_lease(&net);

    // Keep recent disconnects across leases, but not intentional stage or roam exits.
    if (seen_stage && !net.stage && net.error[0]) exclude_disconnects_until = now + 5000000;
    seen_stage = net.stage != 0;
    // Detect a handover that started and finished between two health ticks.
    const bool roam_event = net.roam_successes != seen_roam_successes || net.roam_failures != seen_roam_failures;
    seen_roam_successes = net.roam_successes;
    seen_roam_failures = net.roam_failures;
    // Staged, roaming and intentional leaving events are not link faults.
    const bool exclude = net.stage || net.roaming || roam_event ||
        net.reason == WIFI_REASON_ASSOC_LEAVE || now < exclude_disconnects_until;
    // Compare the cumulative counter with the previous tick.
    const unsigned total = net.disconnects;
    const unsigned delta = total >= seen_disconnects ? total - seen_disconnects : total;
    seen_disconnects = total;
    if (delta && !exclude) add_disconnects(now, delta);
    prune_disconnects(now);

    // Reset all per-lease measurements when the verified lease changes or drops.
    if (token != tracked_lease) {
        stop_ping(now);
        tracked_lease = token;
        connected_since = now;
        reset_signal();
        reset_ping_window();
    }

    // Sample signal only for a verified lease with a current station reading.
    const bool have_rssi = token && net.channel && net.rssi < 0;
    if (have_rssi) sample_rssi(now, net.rssi);
    update_weak(now, token, have_rssi, net.rssi);

    // Read the current gateway before checking the active ping target.
    uint32_t gateway = 0, interface = 0;
    const bool have_gateway = token && station_gateway(&gateway, &interface);
    // Copy the active session identity under the callback lock.
    esp_ping_handle_t hdl;
    unsigned active_lease;
    uint32_t active_gateway;
    portENTER_CRITICAL(&lock);
    hdl = ping_handle;
    active_lease = ping_lease;
    active_gateway = ping_gateway;
    portEXIT_CRITICAL(&lock);
    // Restart when the lease or the known gateway changes.
    if (hdl && (!token || active_lease != token || (have_gateway && active_gateway != gateway))) {
        stop_ping(now);
        reset_ping_window();
        hdl = NULL;
    }
    if (token) {
        drain_mailbox();
        prune_samples(now);
        if (!hdl && have_gateway && now >= session_retry_at) {
            hdl = create_ping_session(token, gateway, interface, now);
            if (!hdl) session_retry_at = now + PING_INTERVAL_US;
        }
        if (hdl && now >= next_probe_at && begin_probe(hdl)) {
            if (esp_ping_start(hdl)) {
                // Release the slot if the driver rejects this probe.
                portENTER_CRITICAL(&lock);
                if (ping_handle == hdl) ping_inflight = false;
                portEXIT_CRITICAL(&lock);
            }
            next_probe_at = now + PING_INTERVAL_US;
        }
    }

    // Aggregate the rolling window into one coherent snapshot.
    health_snapshot_t snap = {0};
    snap.lease = token;
    snap.disconnects_5m = disconnect_count;
    if (token) {
        snap.connected = true;
        snap.connected_s = (uint32_t)((now - connected_since) / 1000000);
        // Publish the RSSI range only when the window holds a sample.
        int low, high;
        if (rssi_bounds(now, &low, &high)) {
            snap.has_rssi = true;
            snap.rssi_min = low;
            snap.rssi_max = high;
        }
        // Sum successful reply latency and consecutive-reply differences.
        uint64_t latency_sum = 0;
        uint32_t jitter_sum = 0, jitter_pairs = 0, previous = 0;
        bool have_previous = false;
        for (unsigned i = 0; i < sample_count; i++) {
            // Visit completed probes in chronological order.
            const ping_sample_t *sample = &samples[(sample_head + i) % PING_SAMPLES];
            if (!sample->reply) continue;
            snap.replies++;
            latency_sum += sample->latency_ms;
            if (have_previous) {
                jitter_sum += sample->latency_ms >= previous ?
                    sample->latency_ms - previous : previous - sample->latency_ms;
                jitter_pairs++;
            }
            previous = sample->latency_ms;
            have_previous = true;
        }
        snap.probes = sample_count;
        // With no replies, report null latency, jitter and loss.
        if (snap.replies) {
            snap.has_latency = true;
            snap.latency_ms = (double)latency_sum / snap.replies;
            if (jitter_pairs) {
                snap.has_jitter = true;
                snap.jitter_ms = (double)jitter_sum / jitter_pairs;
            }
            snap.has_loss = true;
            snap.loss_pct = (double)(snap.probes - snap.replies) * 100.0 / snap.probes;
        }
        snap.weak = weak_active;
    }
    portENTER_CRITICAL(&lock);
    published = snap;
    portEXIT_CRITICAL(&lock);
}

// Report rolling Wi-Fi health without taking the network manager lock.
void wifi_health_report(cJSON *doc, const network_t *net)
{
    if (!doc) return;
    // Copy the last published summary before allocating JSON.
    health_snapshot_t snap;
    portENTER_CRITICAL(&lock);
    snap = published;
    portEXIT_CRITICAL(&lock);
    // Do not pair a previous lease's health with a new or lost lease.
    if (verified_lease(net) != snap.lease) {
        snap.connected = false;
        snap.has_rssi = false;
        snap.probes = snap.replies = 0;
        snap.has_latency = snap.has_jitter = snap.has_loss = false;
        snap.weak = false;
    }
    // Omit the whole object only when allocation fails.
    cJSON *out = cJSON_AddObjectToObject(doc, "wifi_health");
    if (!out) return;
    if (snap.connected) cJSON_AddNumberToObject(out, "connected_s", snap.connected_s);
    else cJSON_AddNullToObject(out, "connected_s");
    cJSON_AddNumberToObject(out, "disconnects_5m", snap.disconnects_5m);
    if (snap.has_rssi) {
        cJSON_AddNumberToObject(out, "rssi_min", snap.rssi_min);
        cJSON_AddNumberToObject(out, "rssi_max", snap.rssi_max);
    } else {
        cJSON_AddNullToObject(out, "rssi_min");
        cJSON_AddNullToObject(out, "rssi_max");
    }
    cJSON_AddNumberToObject(out, "probes", snap.probes);
    cJSON_AddNumberToObject(out, "replies", snap.replies);
    if (snap.has_latency) cJSON_AddNumberToObject(out, "latency_ms", snap.latency_ms);
    else cJSON_AddNullToObject(out, "latency_ms");
    if (snap.has_jitter) cJSON_AddNumberToObject(out, "jitter_ms", snap.jitter_ms);
    else cJSON_AddNullToObject(out, "jitter_ms");
    if (snap.has_loss) cJSON_AddNumberToObject(out, "loss_pct", snap.loss_pct);
    else cJSON_AddNullToObject(out, "loss_pct");
    cJSON_AddBoolToObject(out, "weak", snap.weak);
}
