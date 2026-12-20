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
// Never take the acquisition lock from decoder code.
static portMUX_TYPE decoder_lock = portMUX_INITIALIZER_UNLOCKED;
// Serialize admission and result publication with stream invalidation.
static decoder_stamp_t cursor;
// Cover the entire interval from admission through release of ring storage.
static unsigned outstanding;
// Protect boot totals with the same lock as the active epoch.
static decoder_stats_t stats;

// Renew startup on attachment, not on an isolated transfer gap.
static bool restart;
// Snapshot the mode under the same lock as the attachment fence.
static bool observe;
// Do not publish observations from queued items preceding a known drop.
static uint64_t resume_at;

void decoder_ladder(int lower, int higher, bool shadow)
{
    portENTER_CRITICAL(&decoder_lock);
    // Retire stale work without changing the Beast connection or sample clock.
    cursor.epoch++;
    stats.shadow.intervals = 0;
    resume_at = 0;
    observe = shadow;
    stats.mean_us = stats.shadow_us = 0;
    stats.lower = lower;
    stats.higher = higher;
    restart = true;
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
    // Mode A/C uses F1 directly. Mode S timestamps include the first 56 bits.
    const uint64_t start = length == 2 ? ticks : ticks - 768;
    if (!session || ((start - boundary) & 0xffffffffffffULL) < (1ULL << 47))
        feed_submit(msg, length, ticks, signal, session);
}

// Count only ordinary frames in reception and gain measurements.
static void count_frame(const uint8_t *msg, size_t length, uint64_t ticks, uint8_t signal)
{
    forward_frame(msg, length, ticks, signal);
    if (measuring) shadow_frame(msg, signal);
    frames++;
    if (msg[0] >> 3 == 17 || msg[0] >> 3 == 18) broadcasts++;
}

#ifdef ADSB_PROFILE
// Register once from the pinned task. Only the scheduler on core 1 reads this pointer.
static const void *volatile worker;
// Accumulate across all intervening tasks. Only differences within one block matter.
static volatile uint32_t away;

// Run from IRAM with the scheduler locked. No allocations or FreeRTOS calls.
void IRAM_ATTR decoder_selected(const void *task)
{
    // Ignore repeated selection of the current task and switches before registration.
    static bool displaced;
    // Use the same monotonic clock as the worker, modulo 2^32 microseconds.
    static uint32_t left;
    if (!worker || displaced == (task != worker)) return;
    displaced = !displaced;
    if (displaced) left = esp_timer_get_time();
    else away += (uint32_t)esp_timer_get_time() - left;
}

// Retry if a switch interrupted the wall-clock read. The worker never migrates.
static int64_t stamp(uint32_t *off)
{
    // Match this instant to the off-core accumulator without masking interrupts.
    int64_t now;
    do {
        *off = away;
        now = esp_timer_get_time();
    } while (*off != away);
    return now;
}
#else
// Leave normal builds with the original three clock reads and no hook.
#define stamp(off) esp_timer_get_time()
#endif

// Never join frames across a restart or a known queue loss.
static void process(const transfer_t *item)
{
    // Keep the window and address cache off the worker stack.
    static modes_t decoder;
    // Match overlap to the last processed stream, not the latest arrival.
    static uint32_t epoch;
    // Accumulate elapsed time for 256 published blocks at a time.
    static uint64_t sum_us, meter_us;
    // Do not mix timing data from two gains or modes.
    static unsigned timed;
    portENTER_CRITICAL(&decoder_lock);
    // Discard retired items before doing expensive work.
    bool current = item->stamp.epoch == cursor.epoch;
    // Consume the new attachment marker only for a current transfer.
    bool fresh = current && restart;
    measuring = observe;
    if (fresh) restart = false;
    portEXIT_CRITICAL(&decoder_lock);
    if (!current) return;
    if (fresh) {
        timed = 0;
        sum_us = meter_us = 0;
    }
    // Bind a single mask to the entire block, including retained preambles.
    modes_options_t mask = decoder_options_requested();
    // Keep the gain meter running across option changes on a continuous stream.
    bool gap = fresh || epoch != item->stamp.epoch || decoder.received != item->stamp.first;
    if (gap) shadow_reset(fresh);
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
#ifdef ADSB_PROFILE
    // Track both stages with matching window and stream boundaries.
    static uint64_t off_us, meter_off_us;
    // Sum candidate attempts over the same 256-transfer window as timed blocks.
    static uint64_t floor_sum, preamble_sum, slice_sum, parity_sum;
    // Snapshot the accumulated off-core time at each stage boundary.
    uint32_t before, split, after;
    if (!timed) off_us = meter_off_us = floor_sum = preamble_sum = slice_sum = parity_sum = 0;
#endif
    // Include preemption in the elapsed decode time.
    const int64_t start = stamp(&before);
    modes_feed(&decoder, item->iq, BLOCK_BYTES / 2, count_frame);
    // Measure the same aligned block without scanning mirrored preambles again.
    const int64_t measured = stamp(&split);
    // Keep the candidate private until its stream has been rechecked.
    shadow_t result;
    // Publish at most one half-second observation per block.
    const bool ready = measuring && shadow_block(item->iq, &result);
    // Compare combined processing with the 3413 microsecond delivery interval.
    const int64_t end = stamp(&after);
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
        decoder_options_commit_block(&decoder, broadcasts, end);
        if (elapsed > stats.peak_us) stats.peak_us = elapsed;
        if (ready && item->stamp.first >= resume_at) stats.shadow = result;
        meter_us += end - measured;
        sum_us += elapsed;
#ifdef ADSB_PROFILE
        off_us += after - before;
        meter_off_us += after - split;
        // Fold this block's candidate attempts into the profile window.
        floor_sum += decoder.credits.floor_passes;
        preamble_sum += decoder.credits.preamble_tries;
        slice_sum += decoder.credits.slice_tries;
        parity_sum += decoder.credits.parity_tries;
#endif
        stats.blocks++;
        if (++timed == 256) {
            timed = 0;
            stats.mean_us = sum_us / 256;
            stats.shadow_us = meter_us / 256;
#ifdef ADSB_PROFILE
            stats.wall_total = sum_us;
            stats.meter_total = meter_us;
            stats.away_total = off_us;
            stats.meter_away_total = meter_off_us;
            // Publish the window's attempt counts with its timing totals.
            stats.floor_total = floor_sum;
            stats.preamble_total = preamble_sum;
            stats.slice_total = slice_sum;
            stats.parity_total = parity_sum;
            floor_sum = preamble_sum = slice_sum = parity_sum = 0;
#endif
            meter_us = sum_us = 0;
        }
    }
    portEXIT_CRITICAL(&decoder_lock);
}

// Hold each item until both decoding and publication have finished.
static void decode_task(void *arg)
{
    (void)arg;
#ifdef ADSB_PROFILE
    worker = xTaskGetCurrentTaskHandle();
#endif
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
