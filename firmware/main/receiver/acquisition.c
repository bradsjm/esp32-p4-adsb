#include "acquisition.h"
#include "health.h"
#include "settings.h"
#include "nvs.h"
#include "decoder.h"
#include <string.h>
#include "esp_log.h"
#include "esp_rtl_sdr.h"
#include "esp_rtl_sdr_acquisition.h"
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
// Track the last scored minute and loss counters for this stream.
static unsigned scored, usb_errors, overruns_seen;
// A dropped queue entry invalidates the decoder measurement even without a USB gap.
static uint64_t dropped;
// Configure extended delivery once per installed driver handle.
static bool metadata;
// Keep the attached profile's full nominal gain ladder for this stream.
static int ladder[32];
// Bound the stored ladder and mark it usable for gain resolution.
static unsigned ladder_count;
static bool ladder_valid;
// Limit selectable steps to positive values up to the step nearest 402.
static unsigned ladder_first, ladder_last;
// Measure from the live request to the first admitted block.
static int64_t interrupted;
// Reset the comparison if streaming input becomes discontinuous.
static bool broken;
// Resolve a gain request to the nearest selectable ladder step in driver tie order.
static int effective_gain(int requested)
{
    // Without an attached ladder the raw request stands.
    if (!ladder_valid) return requested;
    // Start from the first selectable step for the nearest-step search.
    int best = ladder[ladder_first];
    // Track the smallest distance seen so far, starting from no step.
    int64_t best_error = INT64_MAX;
    for (unsigned i = ladder_first; i <= ladder_last; i++) {
        // Measure this step against the request in tenths of a dB.
        const int64_t error = (int64_t)requested - ladder[i];
        // Compare distances without favoring later steps on ties.
        const int64_t distance = error < 0 ? -error : error;
        if (distance < best_error) {
            best_error = distance;
            best = ladder[i];
        }
    }
    return best;
}

// Resolve the configured manual gain or the current automatic trial under lock.
static int target_gain(void)
{
    // Read the raw request before resolving it to an attached ladder step.
    const int requested = status.automatic_enabled ? status.automatic.target : status.requested_tenth_db;
    // Report the step the driver applies for this attachment.
    return effective_gain(requested);
}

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
    uint32_t next, serial;
    // Keep the driver sample clock across live tuner transitions.
    uint64_t epoch, origin, index;
    // Reject further delivery on transport failure and serialize live requests.
    bool fault, issue;
    // Distinguish first delivery from later measurement windows.
    bool flowing;
    // Exclude six consecutive matching blocks during automatic settling.
    unsigned guard;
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
    // Return an internally consistent copy, including provisional settings.
    acquisition_t copy = status;
    portEXIT_CRITICAL(&lock);
    return copy;
}

// Reset live readings with the lock held, without losing boot totals.
static void invalidate(void)
{
    if (accepting) decoder_reset();
    accepting = false;
    // Drop the previous attachment's ladder until the next stream queries one.
    ladder_valid = false;
    status.automatic_available = false;
    memset(&samples, 0, sizeof(samples));
    status.measured_sps = status.gain_tenth_db = 0;
}

// Reuse the attached profile's ladder when a live change starts a new observation.
static void segment(int target)
{
    // Report zero neighbors until an attached ladder supplies real steps.
    int lower = 0, higher = 0;
    if (ladder_valid) {
        // Resolve the target to its selectable step before locating it.
        const int wanted = effective_gain(target);
        for (unsigned i = 0; i < ladder_count; i++) {
            if (ladder[i] != wanted) continue;
            // Report the full-ladder neighbors, including steps outside the selectable range.
            lower = i ? ladder[i - 1] : 0;
            higher = i + 1 < ladder_count ? ladder[i + 1] : 0;
        }
    }
    decoder_ladder(lower, higher, status.shadow_enabled);
    scored = 0;
}

// Reserve one serial before releasing the lock to publish a live write.
static void adjust(int64_t now)
{
    segment(target_gain());
    if ((unsigned)target_gain() == status.gain_tenth_db) return;
    interrupted = now;
    // Reserve zero for unconfirmed startup even at serial exhaustion.
    if (samples.serial == UINT32_MAX) {
        samples.fault = true;
        return;
    }
    samples.serial++;
    samples.guard = 0;
    samples.issue = true;
    status.gain_tenth_db = 0;
}

// Exclude uncertain samples without advancing acceptance on a broken clock.
static bool account(const esp_rtl_sdr_iq_block_t *block, const esp_rtl_sdr_sample_meta_t *m,
                    decoder_stamp_t *stamp)
{
    if (!accepting || paused || samples.fault || m->host_timestamp_us <= samples.started) return false;
    // Measure owner deadlines independently of USB timestamps.
    const int64_t now = esp_timer_get_time();
    // Serial one is published only by the drained startup transaction.
    if (!samples.epoch && !block->gain_serial) {
        // Failed startup controls cannot publish serial one. Retire without waiting for a timeout.
        if (m->flags & ESP_RTL_SDR_ACQ_CONTROL_FAILED) samples.fault = true;
        return false;
    }
    // Every admitted or intentionally excluded transfer must have a known duration.
    const bool short_block = block->bytes != BLOCK_BYTES || (block->flags & ESP_RTL_SDR_IQ_FLAG_SHORT_TRANSFER);
    if (short_block) status.short_blocks++;
    if (!block->data || short_block || block->frequency_hz != RX_HZ || block->sample_rate_sps != RX_SPS ||
        !m->epoch || m->sample_count != BLOCK_BYTES / 2 || m->center_frequency_hz != RX_HZ ||
        m->programmed_rate_sps != RX_SPS || (block->flags & ~ESP_RTL_SDR_IQ_FLAG_CONTROL_UNCERTAIN) ||
        (m->flags & (ESP_RTL_SDR_ACQ_CONTROL_FAILED | ESP_RTL_SDR_ACQ_SHORT_TRANSFER |
                     ESP_RTL_SDR_ACQ_USB_ERROR | ESP_RTL_SDR_ACQ_DISCONNECTED))) {
        status.invalid_blocks++;
        samples.fault = true;
        return false;
    }
    if (!samples.epoch) {
        samples.epoch = m->epoch;
        samples.origin = m->sample_index;
        samples.window = now;
    } else {
        // Accept known missing transfers only when both independent counters agree.
        const uint64_t missing = (uint64_t)(uint32_t)(block->sequence - samples.next) * (BLOCK_BYTES / 2);
        if (samples.epoch != m->epoch && interrupted &&
            !(m->flags & ESP_RTL_SDR_ACQ_UNKNOWN_LOSS)) {
            // A drained gain change starts a new epoch and restarts the sample clock.
            samples.epoch = m->epoch;
            samples.origin = m->sample_index;
            samples.window = now;
            samples.pairs = m->sample_count;
            samples.guard = 0;
            broken = true;
            status.gaps++;
            segment(target_gain());
        } else if (samples.epoch != m->epoch || (m->flags & ESP_RTL_SDR_ACQ_UNKNOWN_LOSS) ||
            samples.index + missing != m->sample_index || m->known_lost_samples != missing ||
            !!(m->flags & ESP_RTL_SDR_ACQ_KNOWN_LOSS) != !!missing) {
            status.gaps++;
            samples.fault = true;
            return false;
        } else {
            if (missing) {
                status.gaps++;
                samples.guard = 0;
                broken = true;
                segment(target_gain());
            }
            samples.pairs += BLOCK_BYTES / 2;
        }
    }
    samples.next = block->sequence + 1u;
    samples.index = m->sample_index + m->sample_count;
    samples.last = now;
    // Measure delivered pairs, including deliberate settling exclusions.
    const int64_t elapsed = now - samples.window;
    if (elapsed >= 1000000) {
        status.measured_sps = samples.pairs * 1000000ULL / elapsed;
        samples.pairs = 0;
        samples.window = now;
    }
    if (interrupted && now - interrupted >= 1000000) {
        samples.fault = true;
        return false;
    }
    if (block->flags || block->gain_serial != samples.serial || block->gain_tenth_db != target_gain()) {
        if (!interrupted) samples.fault = true;
        samples.guard = 0;
        status.excluded++;
        return false;
    }
    if (samples.guard < 6) {
        samples.guard++;
        status.excluded++;
        return false;
    }
    if (interrupted) {
        status.automatic.last_pause_ms = (now - interrupted + 999) / 1000;
        status.changes++;
        interrupted = 0;
    }
    if (!samples.flowing) {
        samples.flowing = true;
        status.streams++;
        status.state = "streaming";
    }
    status.gain_tenth_db = target_gain();
    return decoder_reserve(stamp, m->sample_index - samples.origin);
}

// Only the serialized HTTP task changes the maintenance flag.
void acquisition_resume(void)
{
    portENTER_CRITICAL(&lock);
    paused = false;
    progress_bus.paused = false;
    portEXIT_CRITICAL(&lock);
}

// Sample the owner's actual reservation instead of consuming stale acknowledgements.
bool acquisition_pause(void)
{
    // Limit the HTTP wait even if a USB transfer never completes.
    int64_t deadline = esp_timer_get_time() + 5000000;
    portENTER_CRITICAL(&lock);
    paused = true;
    progress_bus.paused = true;
    adaptive_cancel(&status.automatic);
    interrupted = 0;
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

// Accept the pinned driver's positive E4000 steps saved by an earlier attachment.
static const int e4000_gains[] = {15, 40, 65, 90, 115, 140, 165, 190, 215, 240, 290, 340, 420};

// Check stored and live requests against the known ladders and automatic seed.
static bool valid_gain(int gain, unsigned shadow, unsigned automatic)
{
    if (shadow > 1 || automatic > 1) return false;
    if (automatic) return shadow && gain == 364;
    // Accept the R820/V4-family steps used before any profile ladder is known.
    for (unsigned i = 0; i < sizeof(receiver_gains) / sizeof(receiver_gains[0]); i++)
        if (receiver_gains[i] == gain) return true;
    // Accept E4000 steps persisted while an E4000 dongle was attached.
    for (unsigned i = 0; i < sizeof(e4000_gains) / sizeof(e4000_gains[0]); i++)
        if (e4000_gains[i] == gain) return true;
    // Accept a selectable step from the currently attached profile.
    portENTER_CRITICAL(&lock);
    // Report whether the gain belongs to the attached selectable ladder.
    bool attached = false;
    if (ladder_valid)
        for (unsigned i = ladder_first; i <= ladder_last; i++)
            if (ladder[i] == gain) attached = true;
    portEXIT_CRITICAL(&lock);
    return attached;
}

// Copy the attached profile's selectable steps for the dashboard gain selector.
unsigned acquisition_gains(int *out, unsigned max_count)
{
    // Return no steps when the caller provides no destination.
    if (!out || !max_count) return 0;
    portENTER_CRITICAL(&lock);
    // Count the steps copied into the caller buffer.
    unsigned count = 0;
    if (ladder_valid)
        for (unsigned i = ladder_first; i <= ladder_last && count < max_count; i++)
            out[count++] = ladder[i];
    portEXIT_CRITICAL(&lock);
    return count;
}

// Load the user's seed once, before any task can observe the acquisition snapshot.
void acquisition_restore(void)
{
    // Default to fixed monitoring on a first installation or upgrade.
    gain_request_t request = {402, 1, 0};
    // Read a separate key without altering WiFi or forwarding configuration.
    nvs_handle_t handle;
    // A missing key is normal. Other errors leave the startup setting unknown.
    esp_err_t err = nvs_open(SETTINGS_NVS_NAMESPACE, NVS_READONLY, &handle);
    if (!err) {
        // Reject shorter and longer records, even if the leading fields are valid.
        size_t length = sizeof(request);
        err = nvs_get_blob(handle, "gain_v1", &request, &length);
        nvs_close(handle);
        if (!err && (length != sizeof(request) || !valid_gain(request.gain, request.shadow, request.automatic))) return;
    }
    if (err == ESP_ERR_NVS_NOT_FOUND) request = (gain_request_t){402, 1, 0};
    else if (err) return;
    status.saved = request;
    status.requested_tenth_db = request.gain;
    status.shadow_enabled = request.shadow;
    status.automatic_enabled = request.automatic;
    status.automatic = (adaptive_t){.stable = request.gain, .target = request.gain};
}

// Write the accepted request outside the USB lock, including after a temporary change.
esp_err_t acquisition_save(void)
{
    // The web task serializes changes to requested settings.
    const acquisition_t current = acquisition_snapshot();
    // Never save the live trial or the current stable step.
    const gain_request_t request = {current.requested_tenth_db, current.shadow_enabled, current.automatic_enabled};
    // Use one NVS record so flags cannot become detached from the selected gain.
    nvs_handle_t handle;
    // Report write failures without disturbing the active gain.
    esp_err_t err = nvs_open(SETTINGS_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (!err) {
        err = nvs_set_blob(handle, "gain_v1", &request, sizeof(request));
        if (!err) err = nvs_commit(handle);
        nvs_close(handle);
    }
    portENTER_CRITICAL(&lock);
    status.saved = err ? (gain_request_t){0} : request;
    portEXIT_CRITICAL(&lock);
    return err;
}

// The HTTP task serializes gain settings with OTA and never calls the driver.
esp_err_t acquisition_configure(int gain, bool shadow, bool automatic)
{
    if (!valid_gain(gain, shadow, automatic)) return ESP_ERR_INVALID_ARG;
    // Reapplying the current settings must not interrupt capture.
    const acquisition_t before = acquisition_snapshot();
    if (before.requested_tenth_db == gain && before.shadow_enabled == shadow &&
        before.automatic_enabled == automatic) return ESP_OK;
    portENTER_CRITICAL(&lock);
    // A user change can share the live path only on a settled stream.
    if (paused || interrupted || (reserved && (!accepting || !samples.flowing || samples.fault)) ||
        (automatic && !status.automatic_available)) {
        portEXIT_CRITICAL(&lock);
        return ESP_ERR_INVALID_STATE;
    }
    status.requested_tenth_db = gain;
    status.shadow_enabled = shadow;
    status.automatic_enabled = automatic;
    status.automatic = (adaptive_t){.stable = gain, .target = gain};
    // The owner exists before it can publish an active stream.
    const bool wake = accepting;
    if (wake) adjust(esp_timer_get_time());
    portEXIT_CRITICAL(&lock);
    if (wake) xTaskNotify(owner, 1, eSetBits);
    return ESP_OK;
}

// Wake the owner to reconcile current driver state, not replay stale edges.
static void receive(esp_rtl_sdr_event_t event, const void *payload, void *context)
{
    (void)context;
    // The single delivery task emits a legacy label immediately before its extended view.
    static esp_rtl_sdr_iq_block_t label;
    if (event == ESP_RTL_SDR_EVT_IQ_BLOCK) {
        label = *(const esp_rtl_sdr_iq_block_t *)payload;
        label.data = NULL;
        return;
    }
    if (event == ESP_RTL_SDR_EVT_IQ_BLOCK_EX) {
        // Borrow samples only within the extended callback.
        const esp_rtl_sdr_iq_block_ex_t *ex = payload;
        // Restore the exact byte count and gain label from this delivery.
        esp_rtl_sdr_iq_block_t block = label;
        block.data = ex->data;
        // Stamp under the same lock that fences pause and unplug.
        decoder_stamp_t stamp;
        portENTER_CRITICAL(&lock);
        // Copy into PSRAM only after leaving the acquisition lock.
        bool submit = account(&block, &ex->metadata, &stamp);
        if (submit) progress_bus.events[SAMPLE]++;
        portEXIT_CRITICAL(&lock);
        if (submit) decoder_submit(stamp, block.data);
        return;
    }
    if (event == ESP_RTL_SDR_EVT_DISCONNECTED) {
        portENTER_CRITICAL(&lock);
        generation++;
        adaptive_cancel(&status.automatic);
        status.automatic.cooldown = 0;
        interrupted = 0;
        invalidate();
        status.present = false;
        progress_bus.radio = ABSENT;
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
        adaptive_cancel(&status.automatic);
        if (interrupted) {
            status.faults++;
            status.gain_error = err;
        }
        interrupted = 0;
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
    // This target remains reserved until the driver is idle again.
    const int target = request.automatic_enabled ? request.automatic.target : request.requested_tenth_db;
    // Stream the fixed ADS-B channel at the qualified sample rate.
    esp_rtl_sdr_stream_config_t config;
    esp_rtl_sdr_stream_config_default(&config);
    config.preset = ESP_RTL_SDR_PRESET_CUSTOM_HZ;
    config.frequency_hz = RX_HZ;
    config.sample_rate_sps = RX_SPS;
    if (!metadata) {
        // Enable sample indices without a second signal measurement pass.
        esp_rtl_sdr_acquisition_config_t acq;
        esp_rtl_sdr_acquisition_config_default(&acq);
        acq.enabled = true;
        acq.quality_stride_pairs = 0;
        // Configuration is locked after the first start, including across unplug.
        const esp_err_t result = esp_rtl_sdr_configure_acquisition(radio, &acq);
        if (result) {
            retry(epoch, result);
            return;
        }
        metadata = true;
    }
    // Reject queued completions from a previous attachment or stream.
    const int64_t cutoff = esp_timer_get_time();
    // Never adopt a start result after the driver retired that attachment.
    esp_err_t err = esp_rtl_sdr_start(radio, &config);
    check_attempt = err && (errors || overruns);
    if (err) {
        retry(epoch, err);
        return;
    }
    errors = overruns = 0;
    if (!current(epoch)) return;
    // Query the driver's local ladder without submitting a tuner transaction.
    int steps[32];
    // Receive the attached profile's complete nominal ladder.
    size_t count = 0;
    // Require a ladder of at least two ascending steps.
    bool valid = !esp_rtl_sdr_get_tuner_gains(radio, steps, 32, &count) && count >= 2 && count <= 32;
    for (unsigned i = 1; valid && i < count; i++)
        if (steps[i] <= steps[i - 1]) valid = false;
    // Bound selectable steps to positive values up to the step nearest the 402 nominal maximum.
    unsigned first = 0, last = 0;
    // Mark whether any positive step falls inside the selectable bound.
    bool bounded = false;
    // Find the full-ladder index nearest 402, keeping the first step on ties.
    unsigned nearest = 0;
    // Track the smallest distance to 402 seen so far.
    int64_t nearest_error = INT64_MAX;
    for (unsigned i = 0; valid && i < count; i++) {
        // Measure this step against the nominal maximum in tenths of a dB.
        const int64_t error = 402 - (int64_t)steps[i];
        // Compare distances without favoring later steps on ties.
        const int64_t distance = error < 0 ? -error : error;
        if (distance < nearest_error) {
            nearest_error = distance;
            nearest = i;
        }
    }
    for (unsigned i = 0; valid && i <= nearest; i++) {
        if (steps[i] <= 0) continue;
        // Record the first positive step inside the selectable bound.
        if (!bounded) first = i;
        // Extend the selectable range to each positive step inside the bound.
        last = i;
        bounded = true;
    }
    valid = valid && bounded;
    // Enable automatic trials only when the seed step neighbors satisfy the policy bounds.
    bool automatic = false;
    // Resolve the applied target to its nearest selectable step for this stream.
    int applied = target;
    if (valid) {
        // Locate the selectable step nearest the 364 automatic seed.
        unsigned seed = first;
        // Track the smallest distance to the seed seen so far.
        int64_t seed_error = INT64_MAX;
        // Locate the selectable step nearest the raw target for this stream.
        unsigned closest = first;
        // Track the smallest distance to the raw target seen so far.
        int64_t closest_error = INT64_MAX;
        for (unsigned i = first; i <= last; i++) {
            // Measure this step against the automatic seed.
            const int64_t seed_error_i = 364 - (int64_t)steps[i];
            // Compare seed distances without favoring later steps on ties.
            const int64_t seed_distance = seed_error_i < 0 ? -seed_error_i : seed_error_i;
            if (seed_distance < seed_error) {
                seed_error = seed_distance;
                seed = i;
            }
            // Measure this step against the raw target.
            const int64_t error = (int64_t)target - steps[i];
            // Compare distances without favoring later steps on ties.
            const int64_t distance = error < 0 ? -error : error;
            if (distance < closest_error) {
                closest_error = distance;
                closest = i;
            }
        }
        // Report the seed neighbors from the full ladder.
        const int lower = seed ? steps[seed - 1] : 0;
        const int higher = seed + 1 < count ? steps[seed + 1] : 0;
        automatic = lower >= 338 && higher > 0 && higher <= 402;
        applied = steps[closest];
    }
    portENTER_CRITICAL(&lock);
    if (generation == epoch && !paused) {
        ladder_valid = valid;
        if (valid) {
            // Store the attached ladder for gain resolution during this stream.
            memcpy(ladder, steps, count * sizeof(ladder[0]));
            ladder_count = count;
            ladder_first = first;
            ladder_last = last;
        }
        segment(target);
        // Snapshot loss counters before admitting any samples.
        const decoder_stats_t dsp = decoder_snapshot();
        broken = false;
        dropped = dsp.dropped;
        usb_errors = status.usb_errors;
        overruns_seen = status.overruns;
        status.automatic_available = dsp.available && automatic;
        samples.started = cutoff;
        samples.serial = 1;
        accepting = true;
    }
    portEXIT_CRITICAL(&lock);
    // The driver applies AGC-off and the first manual gain in one startup transaction.
    if (current(epoch)) {
        err = esp_rtl_sdr_set_tuner_gain(radio, applied);
        if (err) retry(epoch, err);
    }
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

// Called only by the owner under the admission lock. Never wait on USB here.
static void adapt(int64_t now)
{
    // Check one coherent worker snapshot against the current attachment.
    const decoder_stats_t dsp = decoder_snapshot();
    // Keep the current clock if only the target changes.
    const int before = target_gain();
    // Score whole minutes, never count polls as separate observations.
    const unsigned minute = dsp.shadow.intervals / RECEPTION_INTERVALS;
    if (broken || !status.automatic_available || dropped != dsp.dropped ||
        usb_errors != status.usb_errors || overruns_seen != status.overruns) {
        adaptive_cancel(&status.automatic);
        scored = minute;
        dropped = dsp.dropped;
        usb_errors = status.usb_errors;
        overruns_seen = status.overruns;
        broken = false;
        // Skip the remainder of a minute affected by a transport counter change.
        if (dsp.shadow.intervals % RECEPTION_INTERVALS) scored++;
    } else if (dsp.active && minute > scored) {
        adaptive_step(&status.automatic, dsp.shadow.minute, dsp.lower, dsp.higher);
        scored = minute;
    }
    if (before != target_gain()) adjust(now);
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
    progress_bus.events[OWNER_TICK]++;
    // Distinguish a supported tuner from an enumerated but unsuitable device.
    esp_rtl_sdr_profile_t profile = esp_rtl_sdr_get_profile(radio);
    // Use current state rather than assuming STOPPED means idle.
    esp_rtl_sdr_state_t state = esp_rtl_sdr_get_state(radio);
    // Defer a new start if the previous stream's final snapshot was busy.
    bool counted = collect_stats(state == ESP_RTL_SDR_STATE_IDLE);
    // Query the attached profile's capabilities before issuing RF commands.
    const uint32_t caps = esp_rtl_sdr_get_device_capabilities(radio);
    // Require streaming, retune and manual gain on a high-speed attachment.
    const uint32_t required = ESP_RTL_SDR_CAP_STREAM | ESP_RTL_SDR_CAP_RETUNE | ESP_RTL_SDR_CAP_GAIN;
    bool supported = info.high_speed && (caps & required) == required;
    // Resolve the static profile name outside the callback lock.
    const char *name = info.present ? esp_rtl_sdr_profile_to_name(profile) : NULL;
    portENTER_CRITICAL(&lock);
    if (epoch != generation) {
        portEXIT_CRITICAL(&lock);
        return;
    }
    status.present = info.present;
    progress_bus.radio = !info.present ? ABSENT : supported ? ATTACHED : FOREIGN_RADIO;
    status.profile = name;
    if (accepting && !paused) {
        // A quiet RF environment still produces continuous USB bytes.
        int64_t now = esp_timer_get_time();
        // Allow for the initial tuner setup before enforcing the progress limit.
        int64_t deadline = samples.last ? samples.last + 1000000 : samples.started + 5000000;
        if (interrupted) deadline = interrupted + 1000000;
        if (state == ESP_RTL_SDR_STATE_STREAMING && !samples.fault && now < deadline) {
            if (samples.last && now - samples.started >= 10000000) delay_s = 1;
            if (!interrupted && status.automatic_enabled && samples.flowing) adapt(now);
            // Issue exactly once, outside both the callback and the admission lock.
            const int write = samples.issue ? target_gain() : 0;
            samples.issue = false;
            portEXIT_CRITICAL(&lock);
            if (write && current(epoch)) {
                // Only labeled samples can confirm this queued command.
                const esp_err_t result = esp_rtl_sdr_set_tuner_gain(radio, write);
                if (result) retry(epoch, result);
            }
            return;
        }
        portEXIT_CRITICAL(&lock);
        // Read the transport error before stop clears the stream's progress.
        esp_rtl_sdr_progress_t progress = {.struct_size = sizeof(progress)};
        // Fall back to the owner's reason if the driver has no recorded fault.
        esp_err_t cause = now >= deadline ? ESP_ERR_TIMEOUT : ESP_ERR_INVALID_STATE;
        if (!esp_rtl_sdr_get_progress(radio, &progress) && progress.transport_fault && progress.transport_error)
            cause = progress.transport_error;
        retry(epoch, cause);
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
            progress_bus.radio = SAFE_MODE;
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
