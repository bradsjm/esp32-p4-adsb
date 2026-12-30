#include "decoder.h"
#include "health.h"
#include "modes.h"
#include "feed.h"
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/ringbuf.h"
#include "freertos/task.h"

// ESP-IDF ring storage guarantees four-byte, not eight-byte, alignment.
typedef struct __attribute__((packed, aligned(4))) {
    // Retain sample time independently of worker scheduling.
    decoder_stamp_t stamp;
    // Own these samples until the decoder returns the ring item.
    uint8_t iq[BLOCK_BYTES];
} transfer_t;

// Keep one ring for the lifetime of the receiver, including hot-plug cycles.
static RingbufHandle_t queue;
// Notify the USB owner immediately after publishing a new gain decision.
static TaskHandle_t gain_owner;
// Never take the acquisition lock from decoder code.
static portMUX_TYPE decoder_lock = portMUX_INITIALIZER_UNLOCKED;
// Serialize admission and result publication with stream invalidation.
static decoder_stamp_t cursor;
// Cover the entire interval from admission through release of ring storage.
static unsigned outstanding;
// Protect boot totals with the same lock as the active epoch.
static decoder_stats_t stats;

// Keep readsb's timing across gain writes, but not across new devices or modes.
static gain_policy_t policy;
// Snapshot the active gain table before releasing the acquisition lock.
static int ladder[33], step_count, applied;
// Accumulate elapsed decoder and meter time under the publication lock.
static uint64_t sum_us, meter_us;
// Count accepted blocks across gain adjustments, even during rapid changes.
static unsigned timed;
// Snapshot the mode under the same lock as the attachment fence.
static bool observe;
// Do not publish observations from queued items preceding a known drop.
static uint64_t resume_at;
// Defer worker-owned traffic cleanup until the next eligible transfer.
static bool clear_traffic;

// Invalidate the published window immediately under the decoder lock.
static void reset_traffic(void)
{
    stats.reception = (reception_t){0};
    clear_traffic = true;
}

// Discard complete and partial timing windows when the stream or meter workload changes.
static void reset_timing(void)
{
    stats.mean_us = stats.shadow_us = 0;
    timed = 0;
    sum_us = meter_us = 0;
}

void decoder_ladder(const int *steps, unsigned count, int current, bool shadow, bool reset, bool loss)
{
    portENTER_CRITICAL(&decoder_lock);
    // Retire stale work without changing the Beast connection or sample clock.
    cursor.epoch++;
    stats.shadow.intervals = 0;
    resume_at = 0;
    if (loss || observe != shadow) reset_traffic();
    if (observe != shadow) reset_timing();
    observe = shadow;
    memcpy(ladder, steps, count * sizeof(*steps));
    step_count = count;
    applied = current;
    if (reset) policy = (gain_policy_t){.startup = 8};
    portEXIT_CRITICAL(&decoder_lock);
}

// Retire queued data without waiting for a worker or freeing borrowed memory.
void decoder_reset(void)
{
    portENTER_CRITICAL(&decoder_lock);
    feed_reset();
    cursor.epoch++;
    cursor.first = 0;
    stats.active = false;
    reset_traffic();
    reset_timing();
    progress_bus.current_decode = false;
    stats.shadow.intervals = 0;
    resume_at = 0;
    portEXIT_CRITICAL(&decoder_lock);
}

// Keep the sample clock independent of ring capacity.
bool decoder_reserve(decoder_stamp_t *stamp, uint64_t first)
{
    portENTER_CRITICAL(&decoder_lock);
    // Publish the queue only after its consumer exists.
    bool ready = stats.available;
    if (ready) {
        *stamp = cursor;
        stamp->session = feed_session();
        stamp->first = first;
        outstanding++;
        progress_bus.pending = outstanding;
    }
    portEXIT_CRITICAL(&decoder_lock);
    return ready;
}

// Copy directly into a no-split item without waiting for capacity.
void decoder_submit(decoder_stamp_t stamp, const uint8_t *data)
{
    // Acquire before copying so overload never requires an extra buffer.
    void *slot;
    if (xRingbufferSendAcquire(queue, &slot, sizeof(transfer_t), 0) != pdTRUE) {
        portENTER_CRITICAL(&decoder_lock);
        stats.dropped++;
        if (stamp.epoch == cursor.epoch) {
            stats.shadow.intervals = 0;
            reset_traffic();
            resume_at = stamp.first + BLOCK_BYTES / 2;
        }
        outstanding--;
        progress_bus.pending = outstanding;
        portEXIT_CRITICAL(&decoder_lock);
        return;
    }
    // Copy outside both locks while the USB callback owns the source.
    transfer_t *item = slot;
    item->stamp = stamp;
    memcpy(item->iq, data, sizeof(item->iq));
    portENTER_CRITICAL(&decoder_lock);
    if (outstanding > stats.queue_peak) stats.queue_peak = outstanding;
    portEXIT_CRITICAL(&decoder_lock);
    xRingbufferSendComplete(queue, item);
}

// A paused producer cannot add more work after this check.
bool decoder_busy(void)
{
    portENTER_CRITICAL(&decoder_lock);
    // Include stale items being returned by the consumer.
    bool busy = outstanding != 0;
    portEXIT_CRITICAL(&decoder_lock);
    return busy;
}

// Copy counters before formatting any diagnostics.
decoder_stats_t decoder_snapshot(void)
{
    portENTER_CRITICAL(&decoder_lock);
    // Do not expose pointers to mutable worker data.
    decoder_stats_t copy = stats;
    portEXIT_CRITICAL(&decoder_lock);
    return copy;
}

// Only the synchronous modes_feed callback on the single worker uses these tallies.
static unsigned frames, broadcasts;
// The decoder worker and synchronous frame callback share this block's mode.
static bool measuring;
// The worker alone owns the session associated with the current decode window.
static unsigned session;
// Reject preambles retained from before the first eligible block.
static uint64_t boundary;

// Apply the same session boundary to ordinary and experimental replies.
static void forward_frame(const uint8_t *msg, size_t length, uint64_t ticks, uint8_t signal)
{
    // Remove the first 56 bits from the Mode S timestamp.
    const uint64_t start = ticks - 768;
    if (!session || ((start - boundary) & 0xffffffffffffULL) < (1ULL << 47))
        feed_submit(msg, length, ticks, signal, session);
}

// Keep the active preamble cursor accessible to the synchronous frame callback.
static modes_t decoder;
// Locate accepted frames relative to the gain meter's retained overlap.
static uint64_t first_pair;

// Count only ordinary frames in reception and gain measurements.
static void count_frame(const uint8_t *msg, size_t length, uint64_t ticks, uint8_t signal)
{
    forward_frame(msg, length, ticks, signal);
    if (measuring) shadow_frame(msg, signal, length, decoder.next + GAIN_TAIL - first_pair);
    frames++;
    if (msg[0] >> 3 == 17 || msg[0] >> 3 == 18) broadcasts++;
}

// Never join frames across a restart or a known queue loss.
static void process(const transfer_t *item)
{
    // Match overlap to the last processed stream, not the latest arrival.
    static uint32_t epoch;
    portENTER_CRITICAL(&decoder_lock);
    // Discard retired items before doing expensive work.
    bool current = item->stamp.epoch == cursor.epoch;
    measuring = observe;
    // Do not consume a pending reset on a queued block preceding a drop.
    const bool restart_traffic = current && clear_traffic && item->stamp.first >= resume_at;
    if (restart_traffic) clear_traffic = false;
    portEXIT_CRITICAL(&decoder_lock);
    if (!current) return;
    // Bind a single mask to the entire block, including retained preambles.
    modes_options_t mask = decoder_options_requested();
    // Keep the gain meter running across option changes on a continuous stream.
    bool gap = epoch != item->stamp.epoch || decoder.received != item->stamp.first;
    if (gap || restart_traffic) shadow_reset(restart_traffic || epoch == item->stamp.epoch);
    first_pair = item->stamp.first;
    if (gap || mask != decoder.mask) {
        modes_reset(&decoder);
        decoder.mask = mask;
        decoder.experimental = forward_frame;
        decoder.received = decoder.next = item->stamp.first;
        epoch = item->stamp.epoch;
    }
    // Slide the lower bound with the window so long sessions survive timestamp wrap.
    boundary = 5 * item->stamp.first;
    if (session == item->stamp.session) boundary -= 5 * (BLOCK_BYTES / 2);
    session = item->stamp.session;
    frames = broadcasts = 0;
    decoder.credits = (modes_counts_t){0};
    // Include preemption in the elapsed decode time.
    const int64_t start = esp_timer_get_time();
    modes_feed(&decoder, item->iq, BLOCK_BYTES / 2, count_frame);
    // Time the readsb scan separately from decoding.
    const int64_t measured = esp_timer_get_time();
    // Keep the candidate private until its stream has been rechecked.
    shadow_t result;
    // Publish at most one half-second observation per block.
    const bool ready = measuring && shadow_block(item->iq, &result);
    // Count decoded blocks even if a gain write interrupts the signal window.
    reception_t reception;
    // Publish traffic independently from recommendations.
    const bool traffic_ready = measuring && reception_block(&reception);
    // Compare combined processing with the 3413 microsecond delivery interval.
    const int64_t end = esp_timer_get_time();
    // Include preemption during either stage.
    unsigned elapsed = end - start;
    portENTER_CRITICAL(&decoder_lock);
    if (epoch == cursor.epoch) {
        if (!stats.active) feed_active();
        stats.active = true;
        progress_bus.events[DECODED]++;
        progress_bus.current_decode = true;
        stats.frames += frames;
        stats.df17_18 += broadcasts;
        // Never mix processing times across profile changes or discarded blocks.
        const uint32_t generation = decoder_options_commit_block(&decoder, broadcasts, end);
        if (generation != stats.generation) {
            reset_timing();
            stats.generation = generation;
        }
        if (elapsed > stats.peak_us) stats.peak_us = elapsed;
        if (traffic_ready && item->stamp.first >= resume_at) stats.reception = reception;
        if (ready && item->stamp.first >= resume_at) {
            // Only a complete observation in the current epoch can advance readsb's timers.
            result.target = gain_decide(&policy, result.counts, ladder, step_count, applied, end, &result.reason);
            if (result.intervals > 1) {
                result.up = stats.shadow.up;
                result.down = stats.shadow.down;
            }
            result.up += result.reason == GAIN_QUIET;
            result.down += result.reason >= GAIN_NOISY;
            stats.shadow = result;
        }
        meter_us += end - measured;
        sum_us += elapsed;
        stats.blocks++;
        if (++timed == 256) {
            timed = 0;
            stats.mean_us = sum_us / 256;
            stats.shadow_us = meter_us / 256;
            meter_us = sum_us = 0;
        }
    }
    portEXIT_CRITICAL(&decoder_lock);
    // The owner rechecks the epoch and mode before issuing any control.
    if (ready) xTaskNotify(gain_owner, 1, eSetBits);
}

// Hold each item until both decoding and publication have finished.
static void decode_task(void *arg)
{
    (void)arg;
    for (;;) {
        // Every successful reservation has the same fixed transfer size.
        size_t bytes;
        // Wait only on the consumer side.
        transfer_t *item = xRingbufferReceive(queue, &bytes, portMAX_DELAY);
        if (!item) continue;
        process(item);
        vRingbufferReturnItem(queue, item);
        portENTER_CRITICAL(&decoder_lock);
        outstanding--;
        progress_bus.events[RETURNED]++;
        progress_bus.pending = outstanding;
        portEXIT_CRITICAL(&decoder_lock);
    }
}

// Keep USB and management available even if the decoder does not fit.
void decoder_start(void)
{
    queue = xRingbufferCreateWithCaps(512 * 1024, RINGBUF_TYPE_NOSPLIT, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!queue) return;
    gain_owner = xTaskGetCurrentTaskHandle();
    decoder_options_load();
    modes_prepare();
    gain_init();
    if (xTaskCreatePinnedToCore(decode_task, "modes", 6144, NULL, 10, NULL, 1) != pdPASS) {
        vRingbufferDeleteWithCaps(queue);
        queue = NULL;
        return;
    }
    portENTER_CRITICAL(&decoder_lock);
    stats.available = true;
    progress_bus.decoder = true;
    portEXIT_CRITICAL(&decoder_lock);
}
