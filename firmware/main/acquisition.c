#include "acquisition.h"
#include "decoder.h"
#include <string.h>
#include "esp_log.h"
#include "esp_rtl_sdr.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

// Protect only the small snapshot and callback admission state.
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
// Report disabled until the monitor starts, including in recovery mode.
static acquisition_t status = {.state = "disabled", .requested_tenth_db = 402, .shadow_enabled = true};
// Keep the notification target valid for the lifetime of the driver.
static TaskHandle_t owner;
// Invalidate old operations even if the next attachment uses the same address.
static unsigned generation;
// Prevent delivery during teardown and update handover.
static bool accepting, paused;
// Reserve RF from admission through confirmed idle, including in-flight starts.
static bool reserved;
// Only the owner calls the driver or changes its handle.
static esp_rtl_sdr_handle_t radio;
// Schedule bounded retries independently of USB event traffic.
static int64_t retry_at;
// Increase the delay until stable delivery or a new attachment.
static unsigned delay_s = 1;
// Use a fresh sequence and timing window after every start.
static struct {
    // Bound settling and track continuous delivery in microseconds.
    int64_t started, last, window;
    // Accumulate actual CU8 pairs for the current rate interval.
    uint64_t pairs;
    // Store the next sequence modulo 2^32.
    uint32_t next;
    // Distinguish first delivery from later measurement windows.
    bool flowing;
} samples;
// These driver counters reset on successful stream initialization.
static uint32_t errors, overruns;
// Distinguish failures before v0.99 resets counters from those after submission.
static bool check_attempt;
// Retain the last drained completion stamp until a new attempt reaches USB.
static uint32_t completed, completion_ms;

// Copy only RAM under the callback lock.
acquisition_t acquisition_snapshot(void)
{
    portENTER_CRITICAL(&lock);
    // Return an internally consistent copy, not a pointer to live data.
    acquisition_t copy = status;
    portEXIT_CRITICAL(&lock);
    return copy;
}

// Reset live readings with the lock held, without losing boot totals.
static void invalidate(void)
{
    if (accepting) decoder_reset();
    accepting = false;
    memset(&samples, 0, sizeof(samples));
    status.measured_sps = status.gain_tenth_db = 0;
}

// Reserve only settled, complete blocks under the callback lock.
static bool account(const esp_rtl_sdr_iq_block_t *block, decoder_stamp_t *stamp)
{
    if (!accepting || paused) return false;
    // Use callback time for liveness and delivered rate, not RF timestamps.
    int64_t now = esp_timer_get_time();
    // Only short transfers may contribute fewer than the nominal number of pairs.
    bool short_block = block->bytes < BLOCK_BYTES || (block->flags & ESP_RTL_SDR_IQ_FLAG_SHORT_TRANSFER);
    if (short_block) status.short_blocks++;
    // Start a new clock at the first complete transfer after a missing sequence.
    bool gap = samples.last && block->sequence != samples.next;
    if (samples.last) {
        if (gap) status.gaps++;
        samples.next = block->sequence + 1u;
    }
    if (!block->data || !block->bytes || block->bytes > BLOCK_BYTES || (block->bytes & 1u) ||
        (block->flags & ~ESP_RTL_SDR_IQ_FLAG_SHORT_TRANSFER) || block->frequency_hz != RX_HZ ||
        block->sample_rate_sps != RX_SPS || block->gain_tenth_db != status.requested_tenth_db) {
        status.invalid_blocks++;
        decoder_reset();
        return false;
    }
    if (gap || short_block) decoder_reset();
    if (!samples.last) {
        if (short_block) return false;
        // Discard the settling block before computing the delivered rate.
        samples.window = samples.last = now;
        samples.next = block->sequence + 1u;
        status.gain_tenth_db = status.requested_tenth_db;
        return false;
    }
    if (!samples.flowing) {
        samples.flowing = true;
        status.streams++;
        status.state = "streaming";
    }
    samples.last = now;
    samples.pairs += block->bytes / 2;
    // Measure across full seconds to reduce scheduling jitter.
    int64_t elapsed = now - samples.window;
    if (elapsed >= 1000000) {
        status.measured_sps = samples.pairs * 1000000ULL / elapsed;
        samples.pairs = 0;
        samples.window = now;
    }
    return !short_block && decoder_reserve(stamp);
}

// Only the serialized HTTP task changes the maintenance flag.
void acquisition_resume(void)
{
    portENTER_CRITICAL(&lock);
    paused = false;
    portEXIT_CRITICAL(&lock);
}

// Sample the owner's actual reservation instead of consuming stale acknowledgements.
bool acquisition_pause(void)
{
    // Limit the HTTP wait even if a USB transfer never completes.
    int64_t deadline = esp_timer_get_time() + 5000000;
    portENTER_CRITICAL(&lock);
    paused = true;
    invalidate();
    while (reserved || decoder_busy()) {
        portEXIT_CRITICAL(&lock);
        if (esp_timer_get_time() >= deadline) {
            acquisition_resume();
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
        portENTER_CRITICAL(&lock);
    }
    portEXIT_CRITICAL(&lock);
    return true;
}

// Do not permit driver rounding or zero, which also labels unknown gain.
const int receiver_gains[] = {
    9, 14, 27, 37, 77, 87, 125, 144, 157, 166, 197, 207, 229, 254, 280, 297, 328, 338, 364, 372, 386, 402
};

// The HTTP task serializes gain settings with OTA and never calls the driver.
esp_err_t acquisition_configure(int gain, bool shadow)
{
    // Validate against the same choices the dashboard presents, even without a tuner.
    size_t step = 0;
    while (step < sizeof(receiver_gains) / sizeof(receiver_gains[0]) && receiver_gains[step] != gain) step++;
    if (step == sizeof(receiver_gains) / sizeof(receiver_gains[0])) return ESP_ERR_INVALID_ARG;
    // Reapplying the current settings must not interrupt capture.
    const acquisition_t before = acquisition_snapshot();
    if (before.requested_tenth_db == gain && before.shadow_enabled == shadow) return ESP_OK;
    if (!acquisition_pause()) return ESP_ERR_TIMEOUT;
    portENTER_CRITICAL(&lock);
    status.requested_tenth_db = gain;
    status.shadow_enabled = shadow;
    paused = false;
    portEXIT_CRITICAL(&lock);
    return ESP_OK;
}

// Wake the owner to reconcile current driver state, not replay stale edges.
static void receive(esp_rtl_sdr_event_t event, const void *payload, void *context)
{
    (void)context;
    if (event == ESP_RTL_SDR_EVT_IQ_BLOCK) {
        // The driver lends this buffer until the callback returns.
        const esp_rtl_sdr_iq_block_t *block = payload;
        // Stamp under the same lock that fences pause and unplug.
        decoder_stamp_t stamp;
        portENTER_CRITICAL(&lock);
        // Copy into PSRAM only after leaving the acquisition lock.
        bool submit = account(block, &stamp);
        portEXIT_CRITICAL(&lock);
        if (submit) decoder_submit(stamp, block->data);
        return;
    }
    if (event == ESP_RTL_SDR_EVT_DISCONNECTED) {
        portENTER_CRITICAL(&lock);
        generation++;
        invalidate();
        status.present = false;
        status.profile = NULL;
        status.disconnects++;
        status.state = "waiting";
        portEXIT_CRITICAL(&lock);
    } else if (event != ESP_RTL_SDR_EVT_READY && event != ESP_RTL_SDR_EVT_STOPPED &&
               event != ESP_RTL_SDR_EVT_ERROR) return;
    xTaskNotify(owner, 1u << event, eSetBits);
}

// Reject stale results and give maintenance priority between blocking calls.
static bool current(unsigned epoch)
{
    portENTER_CRITICAL(&lock);
    // Only a live, unpaused attachment can accept further commands.
    bool ok = generation == epoch && !paused;
    portEXIT_CRITICAL(&lock);
    return ok;
}

// Schedule recovery without sleeping through detach or maintenance requests.
static void retry(unsigned epoch, esp_err_t err)
{
    portENTER_CRITICAL(&lock);
    if (epoch == generation && !paused) {
        invalidate();
        status.state = "retrying";
        status.last_error = err;
        status.retries++;
        retry_at = esp_timer_get_time() + delay_s * 1000000LL;
        delay_s = delay_s < 16 ? delay_s * 2 : 30;
    }
    portEXIT_CRITICAL(&lock);
}

// Start only from a verified idle attachment on the owner task.
static void begin_stream(unsigned epoch)
{
    // The reservation prevents a settings change until this start retires.
    const acquisition_t request = acquisition_snapshot();
    // Keep the V3 in tuner mode with the qualified bandwidth defaults.
    esp_rtl_sdr_stream_config_t config;
    esp_rtl_sdr_stream_config_default(&config);
    config.preset = ESP_RTL_SDR_PRESET_CUSTOM_HZ;
    config.frequency_hz = RX_HZ;
    config.sample_rate_sps = RX_SPS;
    // Never adopt a start result after the driver retired that attachment.
    esp_err_t err = esp_rtl_sdr_start(radio, &config);
    check_attempt = err && (errors || overruns);
    if (!err) {
        errors = overruns = 0;
        if (!current(epoch)) return;
        err = esp_rtl_sdr_set_rtl_agc(radio, false);
        if (!err && current(epoch)) err = esp_rtl_sdr_set_tuner_gain(radio, request.requested_tenth_db);
    }
    if (err) {
        retry(epoch, err);
        return;
    }
    // Query the driver's local ladder without submitting a tuner transaction.
    int steps[32], lower = 0, higher = 0;
    // Use only a complete, strictly increasing ladder with both neighbors.
    size_t count = 0;
    if (esp_rtl_sdr_get_tuner_gains(radio, steps, 32, &count) == ESP_OK && count <= 32) {
        for (size_t i = 1; i < count; i++) {
            if (steps[i] <= steps[i - 1]) {
                lower = higher = 0;
                break;
            }
            if (steps[i] == request.requested_tenth_db && i + 1 < count) {
                lower = steps[i - 1];
                higher = steps[i + 1];
            }
        }
    }
    portENTER_CRITICAL(&lock);
    if (generation == epoch && !paused) {
        decoder_ladder(lower, higher, request.shadow_enabled);
        samples.started = esp_timer_get_time();
        accepting = true;
    }
    portEXIT_CRITICAL(&lock);
}

// Account final deltas before allowing another start to reset driver counters.
static bool collect_stats(bool idle)
{
    // Only the owner starts a stream, so drained counters stay stable here.
    esp_rtl_sdr_stream_stats_t stats;
    esp_rtl_sdr_stream_stats_default(&stats);
    if (esp_rtl_sdr_get_stream_stats(radio, &stats)) return false;
    if (check_attempt || (idle && (stats.usb_transfer_errors || stats.buffer_overruns))) {
        // A failed start before submission leaves the preceding statistics intact.
        esp_rtl_sdr_progress_t progress = {.struct_size = sizeof(progress)};
        if (esp_rtl_sdr_get_progress(radio, &progress)) return false;
        if (check_attempt && (completed != progress.completion_count || completion_ms != progress.last_completion_ms)) {
            errors = overruns = 0;
            check_attempt = false;
        }
        completed = progress.completion_count;
        completion_ms = progress.last_completion_ms;
    }
    portENTER_CRITICAL(&lock);
    status.usb_errors += stats.usb_transfer_errors - errors;
    status.overruns += stats.buffer_overruns - overruns;
    portEXIT_CRITICAL(&lock);
    errors = stats.usb_transfer_errors;
    overruns = stats.buffer_overruns;
    return true;
}

// Reconcile a level snapshot even if several events shared one notification.
static void reconcile(void)
{
    // Reset retries when the previous attachment has retired.
    static unsigned seen;
    portENTER_CRITICAL(&lock);
    // Capture the fence before any driver query can block.
    unsigned epoch = generation;
    portEXIT_CRITICAL(&lock);
    if (seen != epoch) {
        seen = epoch;
        delay_s = 1;
        retry_at = 0;
    }
    // Query under driver locks only, never inside the callback critical section.
    esp_rtl_sdr_device_info_t info = {0};
    if (esp_rtl_sdr_get_device_info(radio, &info)) return;
    // Distinguish a supported tuner from an enumerated but unsuitable device.
    esp_rtl_sdr_profile_t profile = esp_rtl_sdr_get_profile(radio);
    // Use current state rather than assuming STOPPED means idle.
    esp_rtl_sdr_state_t state = esp_rtl_sdr_get_state(radio);
    // Defer a new start if the previous stream's final snapshot was busy.
    bool counted = collect_stats(state == ESP_RTL_SDR_STATE_IDLE);
    // Only issue RF commands to the qualified high-speed profile.
    bool supported = info.high_speed && profile == ESP_RTL_SDR_PROFILE_BLOG_V3;
    // Resolve the static profile name outside the callback lock.
    const char *name = info.present ? esp_rtl_sdr_profile_to_name(profile) : NULL;
    portENTER_CRITICAL(&lock);
    if (epoch != generation) {
        portEXIT_CRITICAL(&lock);
        return;
    }
    status.present = info.present;
    status.profile = name;
    if (accepting && !paused) {
        // A quiet RF environment still produces continuous USB bytes.
        int64_t now = esp_timer_get_time();
        // Allow for the initial tuner setup before enforcing the progress limit.
        int64_t deadline = samples.last ? samples.last + 1000000 : samples.started + 5000000;
        if (state == ESP_RTL_SDR_STATE_STREAMING && now < deadline) {
            if (samples.last && now - samples.started >= 10000000) delay_s = 1;
            portEXIT_CRITICAL(&lock);
            return;
        }
        portEXIT_CRITICAL(&lock);
        retry(epoch, now >= deadline ? ESP_ERR_TIMEOUT : ESP_ERR_INVALID_STATE);
        return;
    }
    invalidate();
    if (state != ESP_RTL_SDR_STATE_IDLE) {
        status.state = "stopping";
        portEXIT_CRITICAL(&lock);
        // On busy or timeout the driver keeps ownership. Retry on the next pass.
        esp_rtl_sdr_stop(radio, 250);
        return;
    }
    // Pause is acknowledged only when no call or active stream remains.
    bool start = counted && !paused && info.present && supported && esp_timer_get_time() >= retry_at;
    reserved = start;
    status.state = paused ? "paused" : !info.present ? "waiting" : !supported ? "unsupported" :
                   start ? "starting" : "retrying";
    portEXIT_CRITICAL(&lock);
    if (start && current(epoch)) begin_stream(epoch);
}

// Keep one installed host across detachments and retire partial installs first.
static void monitor(void *arg)
{
    (void)arg;
    decoder_start();
    // Publish the callback target before starting any driver task.
    owner = xTaskGetCurrentTaskHandle();
    // Use callbacks only, without a second undrained pull queue.
    esp_rtl_sdr_config_t config;
    esp_rtl_sdr_config_default(&config);
    config.delivery_mode = ESP_RTL_SDR_DELIVERY_CALLBACK;
    config.transfer_count = 4;
    config.transfer_bytes = BLOCK_BYTES;
    config.usb_task_core_id = 0;
    config.event_cb = receive;
    for (;;) {
        // Failed installation can return a handle solely for cleanup.
        esp_err_t err = esp_rtl_sdr_install(&config, &radio);
        if (!err) break;
        while (radio && esp_rtl_sdr_uninstall(radio) != ESP_OK) vTaskDelay(pdMS_TO_TICKS(500));
        radio = NULL;
        if (err == ESP_RTL_SDR_ERR_USB_SAFE_MODE) {
            portENTER_CRITICAL(&lock);
            status.state = "disabled";
            status.last_error = err;
            portEXIT_CRITICAL(&lock);
            vTaskDelete(NULL);
            return;
        }
        // No callbacks survive successful cleanup of a partial install.
        retry(generation, err);
        // Delay failed installations even if an update has disabled RF retries.
        int64_t wait = retry_at - esp_timer_get_time();
        vTaskDelay(pdMS_TO_TICKS(wait > 1000000 ? wait / 1000 : 1000));
    }
    // Log transitions only, never individual transfers.
    const char *previous = "";
    for (;;) {
        reconcile();
        // Keep logging outside the callback lock.
        acquisition_t snapshot = acquisition_snapshot();
        if (strcmp(previous, snapshot.state)) {
            ESP_LOGI("receiver", "%s, last error: %d", snapshot.state, snapshot.last_error);
            previous = snapshot.state;
        }
        xTaskNotifyWait(0, UINT32_MAX, NULL, pdMS_TO_TICKS(250));
    }
}

// Do not fail boot or watchdog supervision if USB resources are unavailable.
void acquisition_start(void)
{
    if (xTaskCreate(monitor, "receiver", 8192, NULL, 5, NULL) != pdPASS) {
        portENTER_CRITICAL(&lock);
        status.last_error = ESP_ERR_NO_MEM;
        portEXIT_CRITICAL(&lock);
    }
}
