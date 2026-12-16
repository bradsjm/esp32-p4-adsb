// Serialize asynchronous gain changes without blocking the USB or DSP tasks.
#include <stdio.h>
#include <stdatomic.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "gain_radio.h"
#include "autogain.h"
#include "feed.h"

// Only automatic bench builds may request a second gain setting.
#if CONFIG_P4_GAIN_AUTO
#define MODE "auto"
#elif CONFIG_P4_GAIN_SHADOW
#define MODE "shadow"
#else
#define MODE "fixed"
#endif

// Carry one complete observation to the sole control owner.
typedef struct {
    // Reject delayed recommendations from an earlier input segment.
    unsigned segment;
    // Deliver all threshold crossings together.
    gain_counts_t counts;
} observation_t;

// Keep the few fields that cross task boundaries under one short lock.
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
// Use the lock order gain then feed, never the reverse.
static gain_stamp_t cursor;
// Track the exact driver epoch accepted for this step.
static uint64_t epoch;
// The request has no authority until a successful CONTROL event arrives.
static bool waiting, stopped;
// Exclude six consecutive transfers after confirmation or invalid input.
static unsigned guard;
// Bound confirmation with monotonic time, independent of console operations.
static int64_t deadline;
// Distinguish an unknown setting from the valid zero-dB step.
static int confirmed = -1, target = -1;
// Count guarded or unconfirmed blocks separately from application drops.
static unsigned excluded, faults, restarts;
// Expose the last complete decision, including shadow recommendations.
static gain_counts_t latest;
// Store the reason and suggested nominal gain for serial diagnostics.
static int reason, suggested = -1;
// Publish DSP timing without locking at sample frequency.
static atomic_uint mean_us, peak_us;
// Stop measuring after a terminal fault or a return to fixed gain.
static atomic_bool measuring;
// Retain the installed handle for this single stream only.
static esp_rtl_sdr_handle_t radio;
// Copy the ordered native manual gain steps in tenths of a dB.
static int ladder[48];
// Index the initial step nearest the qualified 40.2 dB setting.
static unsigned initial, length;
// Wake the task as soon as the last settling block has been excluded.
static SemaphoreHandle_t settled;
// Bound the asynchronous statistics handoff to one observation.
static QueueHandle_t observations;

bool gain_prepare(esp_rtl_sdr_handle_t handle, const int *steps, size_t count)
{
    if (!count || count > 48) return false;
    for (unsigned i = 0; i < count; i++) {
        if (steps[i] < 0 || (i && steps[i] <= steps[i-1])) return false;
        ladder[i] = steps[i];
        if (abs(steps[i] - 402) < abs(steps[initial] - 402)) initial = i;
    }
    radio = handle;
    length = count;
    // Require the driver's per-acquisition success flag, even for zero dB.
    esp_rtl_sdr_acquisition_config_t config;
    esp_rtl_sdr_acquisition_config_default(&config);
    config.enabled = true;
    config.quality_stride_pairs = 0;
    if (esp_rtl_sdr_configure_acquisition(radio, &config) != ESP_OK) return false;
#if CONFIG_P4_GAIN_AUTO || CONFIG_P4_GAIN_SHADOW
    gain_init();
    observations = xQueueCreate(1, sizeof(observation_t));
    if (!observations) return false;
    measuring = true;
#endif
    settled = xSemaphoreCreateBinary();
    return settled != NULL;
}

// Invalidate the old clock before the driver can pause USB transfers.
static void retire(void)
{
    cursor.first = 0;
    cursor.generation = feed_restart();
    cursor.segment++;
}

void gain_stop(void)
{
    portENTER_CRITICAL(&lock);
    stopped = true;
    measuring = false;
    confirmed = -1;
    feed_stop();
    portEXIT_CRITICAL(&lock);
}

void gain_drop(void)
{
    portENTER_CRITICAL(&lock);
    cursor.segment++;
    portEXIT_CRITICAL(&lock);
}

bool gain_accept(const esp_rtl_sdr_iq_block_t *b, const esp_rtl_sdr_sample_meta_t *m, gain_stamp_t *stamp)
{
    // Only the delivery task tracks the previous callback sequence.
    static uint32_t expected;
    // Never use a short, uncertain or mislabelled transfer as confirmation.
    const bool complete = b->bytes == 16384 && !b->flags && b->frequency_hz == 1090000000 &&
        b->sample_rate_sps == 2400000 && m->sample_count == 8192 && m->center_frequency_hz == 1090000000 &&
        m->programmed_rate_sps == 2400000 && !(m->flags & ESP_RTL_SDR_ACQ_CONTROL_FAILED);
    // A discontinuity at the control boundary is expected, not proof of continuity.
    const bool gap = b->sequence != expected || (m->flags & (ESP_RTL_SDR_ACQ_UNKNOWN_LOSS | ESP_RTL_SDR_ACQ_KNOWN_LOSS));
    expected = b->sequence + 1;
    // Post the notification only after releasing the cross-core lock.
    bool wake = false, accept = false;
    portENTER_CRITICAL(&lock);
    if (!stopped && target >= 0) {
        // Match the label from the legacy callback to the same extended block.
        const bool valid = complete && b->gain_tenth_db == target;
        if (waiting && epoch == 0 && valid && (m->flags & ESP_RTL_SDR_ACQ_CONTROL)) {
            epoch = m->epoch;
            guard = 5; // This first complete block counts toward the six.
        } else if (epoch && (!valid || gap || m->epoch != epoch)) {
            if (!waiting && !guard) retire();
            guard = 6;
            if (!waiting && valid) epoch = m->epoch;
        } else if (epoch && guard) {
            if (!--guard && waiting && esp_timer_get_time() < deadline) {
                confirmed = target;
                waiting = false;
                wake = true;
            }
        } else if (epoch && !waiting) {
            *stamp = cursor;
            cursor.first += 8192;
            accept = true;
        }
        if (!accept) excluded++;
    }
    portEXIT_CRITICAL(&lock);
    if (wake) xSemaphoreGive(settled);
    return accept;
}

// Commit the decision under the same lock that validates its segment.
static void begin(unsigned index)
{
    if (target >= 0) {
        retire();
        restarts++;
    }
    confirmed = -1;
    target = ladder[index];
    waiting = true;
    epoch = 0;
    guard = 0;
    deadline = esp_timer_get_time() + 1000000;
}

// Wait only for the current request, even if an old wakeup arrives late.
static bool apply(unsigned index)
{
    // Neither request acceptance nor a wakeup alone proves application.
    const bool queued = esp_rtl_sdr_set_tuner_gain(radio, ladder[index]) == ESP_OK;
    for (;;) {
        portENTER_CRITICAL(&lock);
        // Use an absolute deadline to bound driver and semaphore delays together.
        const int64_t left = deadline - esp_timer_get_time();
        if (stopped || !queued || !waiting || left <= 0) {
            // Disarm a failed request before admitting a fallback.
            const bool ok = !stopped && queued && !waiting && confirmed == ladder[index];
            if (!ok) {
                faults++;
                epoch = 0;
                waiting = false;
                target = confirmed = -1;
            }
            portEXIT_CRITICAL(&lock);
            return ok;
        }
        portEXIT_CRITICAL(&lock);
        xSemaphoreTake(settled, pdMS_TO_TICKS(left / 1000) + 1);
    }
}

// Own every tuner request, including the bounded fallback to fixed gain.
static void control(void *arg)
{
    portENTER_CRITICAL(&lock);
    if (stopped) {
        portEXIT_CRITICAL(&lock);
        vTaskDelete(NULL);
        return;
    }
    begin(initial);
    portEXIT_CRITICAL(&lock);
    // Keep the last confirmed index in RAM only.
    unsigned current = initial;
    // Track consecutive valid observations within one segment.
    unsigned segment = 0;
    // Never reactivate startup acceleration after a gain transition.
    gain_policy_t policy = {.startup = 4};
    if (!apply(current)) {
        gain_stop();
        vTaskDelete(NULL);
        return;
    }
    // Fixed mode needs no observation queue or resident control task.
    observation_t item;
    while (measuring && xQueueReceive(observations, &item, portMAX_DELAY)) {
        if (segment != item.segment) policy.quiet = 0;
        segment = item.segment;
        portENTER_CRITICAL(&lock);
        if (stopped || segment != cursor.segment || waiting || guard) {
            portEXIT_CRITICAL(&lock);
            continue;
        }
        latest = item.counts;
        // Choose only an adjacent supported index and suppress endpoint writes.
        const gain_reason_t decision = gain_decide(&policy, latest);
        // Preserve the current index at a limit or on a hold decision.
        unsigned next = current;
        if (decision == GAIN_QUIET && current + 1 < length) next++;
        if (decision >= GAIN_NOISY && current) next--;
        suggested = ladder[next];
        reason = decision;
#if CONFIG_P4_GAIN_AUTO
        if (current != next) begin(next);
#endif
        portEXIT_CRITICAL(&lock);
#if CONFIG_P4_GAIN_AUTO
        if (current != next) {
            if (!apply(next)) {
                portENTER_CRITICAL(&lock);
                // Never restart a terminally detached receiver.
                const bool recover = !stopped;
                measuring = false;
                suggested = -1;
                if (recover) begin(current);
                portEXIT_CRITICAL(&lock);
                if (recover && !apply(current)) gain_stop();
                break;
            }
            gain_applied(&policy, decision, length);
            current = next;
        }
#endif
    }
    vTaskDelete(NULL);
}

bool gain_start(void)
{
    return xTaskCreatePinnedToCore(control, "gain", 4096, NULL, 6, NULL, 0) == pdPASS;
}

void gain_observe(const uint8_t *iq, unsigned segment)
{
#if CONFIG_P4_GAIN_AUTO || CONFIG_P4_GAIN_SHADOW
    if (!measuring) return;
    // The decoder task alone owns partial windows and timing totals.
    static gain_meter_t meter;
    // Start a new half-second after a queue loss or a clock change.
    static unsigned previous, blocks, elapsed;
    if (segment != previous) meter = (gain_meter_t){0};
    previous = segment;
    // Time the measurement separately from decoding and queue handling.
    const int64_t start = esp_timer_get_time();
    // Copy only completed counts to the control task.
    observation_t item = {.segment = segment};
    // A missed observation breaks the quiet streak but not the sample clock.
    if (gain_measure(&meter, iq, &item.counts) && !xQueueSend(observations, &item, 0)) gain_drop();
    // Publish averages with the same cadence as the decoder statistics.
    const unsigned us = esp_timer_get_time() - start;
    if (us > peak_us) peak_us = us;
    elapsed += us;
    if (++blocks == 256) {
        mean_us = elapsed / blocks;
        blocks = elapsed = 0;
    }
#endif
}

void gain_report(void)
{
    portENTER_CRITICAL(&lock);
    // Take a coherent snapshot but never print inside the critical section.
    const gain_counts_t counts = latest;
    // Use -1 when the new step has not settled.
    const int gain = guard ? -1 : confirmed, request = target, proposal = suggested, why = reason;
    // Distinguish fallback from an active closed loop.
    const char *mode = faults && !stopped ? "fallback" : MODE;
    // Distinguish planned restarts and guarded blocks from decoder overload.
    const unsigned changes = restarts, skipped = excluded, errors = faults, halted = stopped;
    portEXIT_CRITICAL(&lock);
    printf("AGC mode=%s gain=%d target=%d next=%d reason=%d low=%u high=%u loud=%u changes=%u excluded=%u faults=%u stopped=%u mean_us=%u peak_us=%u\n",
           mode, gain, request, proposal, why, counts.low, counts.below_high, counts.loud,
           changes, skipped, errors, halted, mean_us, peak_us);
}
