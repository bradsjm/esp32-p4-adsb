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
// Require an initial control epoch, then one new live serial per request.
static uint32_t serial;
// Measure sample positions relative to the current Beast origin.
static uint64_t origin;
// Track complete observations even when their RF data cannot be used.
static uint64_t expected_index;
// Separate a pending request from a terminal stream fault.
static bool waiting, stopped;
// Exclude six consecutive transfers after confirmation or invalid input.
static unsigned guard;
// Bound confirmation with monotonic time, independent of console operations.
static int64_t deadline;
// Distinguish an unknown setting from the valid zero-dB step.
static int confirmed = -1, target = -1;
// Count guarded or unconfirmed blocks separately from application drops.
static unsigned excluded, faults, resets;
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

// Retire the socket only when the sample timeline cannot be reconstructed.
static void retire(void)
{
    resets++;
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
    // Check the transport separately from the tuner label during live writes.
    const bool complete = b->bytes == 16384 && b->frequency_hz == 1090000000 &&
        b->sample_rate_sps == 2400000 && m->sample_count == 8192 && m->center_frequency_hz == 1090000000 &&
        m->programmed_rate_sps == 2400000 && m->epoch &&
        !(b->flags & ~ESP_RTL_SDR_IQ_FLAG_CONTROL_UNCERTAIN) &&
        !(m->flags & (ESP_RTL_SDR_ACQ_CONTROL_FAILED | ESP_RTL_SDR_ACQ_SHORT_TRANSFER |
                      ESP_RTL_SDR_ACQ_USB_ERROR | ESP_RTL_SDR_ACQ_DISCONNECTED));
    // A missing application delivery is known only when both counters agree.
    const uint64_t missing = (uint64_t)(uint32_t)(b->sequence - expected) * 8192;
    expected = b->sequence + 1;
    // The unmodified fixed and shadow drivers use only startup confirmation.
#if CONFIG_P4_GAIN_AUTO
    const uint32_t applied = b->gain_serial;
#else
    const uint32_t applied = 0;
#endif
    // Post the notification only after releasing the cross-core lock.
    bool wake = false, accept = false;
    portENTER_CRITICAL(&lock);
    if (!stopped && target >= 0) {
        // Confirm startup only at the successful manual control boundary.
        const bool match = complete && !b->flags && applied == serial && b->gain_tenth_db == target;
        if (!epoch) {
            if (match && (m->flags & ESP_RTL_SDR_ACQ_CONTROL)) {
                epoch = m->epoch;
                origin = m->sample_index;
            }
        } else {
            // Do not compress the clock across stale, transitional or settling blocks.
            const bool continuous = complete && epoch == m->epoch &&
                !(m->flags & ESP_RTL_SDR_ACQ_UNKNOWN_LOSS) &&
                m->sample_index == expected_index + missing && m->known_lost_samples == missing &&
                !!(m->flags & ESP_RTL_SDR_ACQ_KNOWN_LOSS) == !!missing;
            if (!continuous) {
                retire();
                origin = m->sample_index;
                epoch = m->epoch;
                guard = 6;
            } else if (missing || !match) {
                if (!guard) cursor.segment++;
                guard = 6;
            }
        }
        if (epoch && match) {
            if (guard) {
                if (!--guard && waiting && esp_timer_get_time() < deadline) {
                    confirmed = target;
                    waiting = false;
                    wake = true;
                }
            } else if (!waiting) {
                cursor.first = m->sample_index - origin;
                *stamp = cursor;
                accept = true;
            }
        }
        expected_index = m->sample_index + m->sample_count;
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
        cursor.segment++;
        serial++;
    }
    confirmed = -1;
    target = ladder[index];
    waiting = true;
    guard = 6;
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
            // A queued timeout may still change hardware. Never issue a competing fallback.
            const bool ok = !stopped && queued && !waiting && confirmed == ladder[index];
            if (!ok) {
                faults++;
                measuring = false;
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

// Own every tuner request for this one-shot stream.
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
                gain_stop();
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
    // Distinguish gain requests from actual clock resets.
    const unsigned requests = serial, clocks = resets, skipped = excluded, errors = faults, halted = stopped;
    portEXIT_CRITICAL(&lock);
    printf("AGC mode=%s gain=%d target=%d next=%d reason=%d low=%u high=%u loud=%u changes=%u resets=%u excluded=%u faults=%u stopped=%u mean_us=%u peak_us=%u\n",
           MODE, gain, request, proposal, why, counts.low, counts.below_high, counts.loud,
           requests, clocks, skipped, errors, halted, mean_us, peak_us);
}
