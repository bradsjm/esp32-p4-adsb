// Compare complete paired passes. Missing publication or misordered input invalidates the run.
// The earlier trial measured only modes_feed and did not cover the gain boundary.
#include <stdlib.h>
#include <stdio.h>
#include <stdatomic.h>
#include "arms.inc"

// Use a fresh replay clock for every arm; never advance the USB cursor with replay data.
enum { BLOCKS = 320, WARM = 8, ARMS = 37, RUNS = 74, SKIP = 1024 };
// Store exact order statistics without sorting in the timed section.
typedef struct { unsigned sum, p99, peak, late; } metric_t;
// Each published row becomes immutable before the HTTP task reads it.
typedef struct {
    unsigned arm, normal, repaired, frames, candidates, published, rollover, stack;
    unsigned events[4];
    metric_t decode, worker;
} result_t;
// One worker owns the current pass and two reusable sample arrays.
static result_t row;
// Preserve raw nanoseconds on the host and microseconds on the P4.
#ifdef ESP_PLATFORM
enum { TICKS_PER_US = 1 };
#else
enum { TICKS_PER_US = 1000 };
#endif
static unsigned elapsed_ticks[2][BLOCKS];
static unsigned index_in_pass;
static modes_t replay;
static unsigned arm;
static bool final_arm;
static int64_t bucket_time;
// Cross-check publication against the ordinary callback count.
static unsigned observed_es;
// The generated options module resets its own private ledger between passes.
extern void timing_reset(unsigned mask);
extern unsigned timing_minute(void);

// Include corrected payload bytes even in controls with attribution compiled out.
void timing_experimental(const uint8_t *msg, unsigned n)
{
#ifdef VERIFY_OUTPUT
    verify_event(msg,n,0,0,true);
#endif
    row.candidates++;
    for (unsigned i = 0; i < n; i++) row.repaired = 33u * row.repaired + msg[i];
}

// Keep the same meter and disabled-output callback work across all arms.
static void capture_frame(const uint8_t *msg, size_t n, uint64_t ticks, uint8_t signal)
{
#ifdef VERIFY_OUTPUT
    verify_event(msg,n,ticks,signal,false);
#endif
    row.frames++;
    observed_es += (msg[0] >> 3) == 17 || (msg[0] >> 3) == 18;
    for (unsigned i = 0; i < n; i++) row.normal = 33u * row.normal + msg[i];
    row.normal = 33u * row.normal + (unsigned)ticks;
    row.normal = 33u * row.normal + signal;
    count_frame(msg, n, ticks, signal);
}

// Reset state outside the clocks, including after warmup.
static void begin_pass(unsigned id)
{
    arm = id;
    final_arm = id && id % 3 == 0;
    row = (result_t){.arm = id};
    observed_es = 0;
    shadow_reset(true);
    modes_reset(&replay);
    stock_reset();
    replay.mask = masks[id];
    timing_reset(replay.mask);
}

// Run the same production entry point with independent state in the historical control.
static void run_block(const uint8_t *iq, unsigned pairs)
{
    if (!arm) stock_feed(iq, pairs, capture_frame);
    else runners[arm](&replay, iq, pairs, capture_frame);
}

// Sort after the worker clock stops. Avoid dynamic allocation on the decoder task.
static metric_t summarize(unsigned *values)
{
    metric_t result = {0};
    for (unsigned i = 0; i < BLOCKS; i++) {
        unsigned value = values[i];
        if (value > UINT32_MAX-result.sum) abort();
        result.sum += value;
        result.late += value > (8192 * 10 * TICKS_PER_US / 24);
        unsigned j = i;
        while (j && values[j-1] > value) { values[j] = values[j-1]; j--; }
        values[j] = value;
    }
    result.p99 = values[316];
    result.peak = values[319];
    return result;
}

// Check each periodic operation at its required one-based block index.
static bool record_block(int64_t decode, int64_t worker, bool ready, bool published)
{
    unsigned i = index_in_pass;
    unsigned b = i + 1;
    if (decode <= 0 || worker < decode || worker > 1000000LL*TICKS_PER_US || i >= BLOCKS ||
        ready != (b == 147 || b == 293) || published != (b == 256)) return false;
    if (final_arm && timing_minute() != (b >= 160)) return false;
    if (ready) row.events[b == 147 ? 0 : 3] = worker;
    if (published) row.events[2] = worker;
    if (b == 160 && final_arm) { row.events[1] = worker; row.rollover++; }
    elapsed_ticks[0][i] = decode;
    elapsed_ticks[1][i] = worker;
    if (b < BLOCKS) return true;
    if (final_arm) {
        // Check measured credits before draining the synthetic tail.
        static decoder_options_t snap;
        decoder_options_snapshot(&snap, bucket_time);
        if (snap.session.stock_es + snap.session.extra_es != observed_es) return false;
        if (!snap.generation || snap.active != masks[arm] || snap.session.experimental_es + snap.session.counts[7] != row.candidates) return false;
        for (unsigned j = 0; j < 8; j++) row.published += snap.session.counts[j];
    }
    run_block(NULL, 0);
    row.decode = summarize(elapsed_ticks[0]);
    row.worker = summarize(elapsed_ticks[1]);
    return true;
}

// Use a compact response so polling does not repeatedly serialize earlier passes.
static void format_row(char *out, size_t size, const result_t *r)
{
    snprintf(out, size, "%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u",
        r->arm, r->normal, r->repaired, r->frames, r->candidates, r->published, r->rollover, r->stack,
        r->events[0], r->events[1], r->events[2], r->events[3],
        r->decode.sum, r->decode.p99, r->decode.peak, r->decode.late,
        r->worker.sum, r->worker.p99, r->worker.peak, r->worker.late);
}

#ifdef ESP_PLATFORM
#include "esp_rom_crc.h"
#include "cJSON.h"
#endif
#if defined(ESP_PLATFORM) || defined(SIMULATE)
// Allocate the capture and immutable rows outside internal RAM.
static uint8_t *samples;
static result_t *rows;
static atomic_int completed;
static unsigned checksum;
static unsigned progress;

// Refuse partial measurements if either allocation fails.
static void timing_init(void)
{
    samples = heap_caps_malloc(BLOCKS * BLOCK_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    rows = heap_caps_malloc(RUNS * sizeof(*rows), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!samples || !rows) completed = -1;
    prepare_arms();
}

#ifdef ESP_PLATFORM
// The HTTP task reads only finished rows. The query cursor is not persistent.
void timing_report(cJSON *doc, unsigned first)
{
    int count = completed;
    cJSON_AddNumberToObject(doc, "completed", count);
    if (count <= 0) return;
    cJSON_AddNumberToObject(doc, "capture_crc", checksum);
    cJSON *list = cJSON_AddArrayToObject(doc, "rows");
    if (!list) return;
    for (unsigned i = first; i < (unsigned)count && i - first < 4; i++) {
        char line[256];
        format_row(line, sizeof(line), rows+i);
        cJSON_AddItemToArray(list, cJSON_CreateString(line));
    }
}

#endif

// Pace each warmup and measured call with one live USB transfer.
static const uint8_t *select_block(const uint8_t *live, bool gap, bool *reset, bool *warm)
{
    if (gap && progress >= SKIP && completed < RUNS) completed = -2;
    if (completed < 0 || completed == RUNS) return NULL;
    unsigned p = progress++;
    if (p < SKIP) return NULL;
    p -= SKIP;
    if (p < BLOCKS) {
        memcpy(samples + p * BLOCK_BYTES, live, BLOCK_BYTES);
        checksum = esp_rom_crc32_le(checksum, live, BLOCK_BYTES);
        return NULL;
    }
    p -= BLOCKS;
    unsigned pass = p / (BLOCKS + WARM), pos = p % (BLOCKS + WARM);
    *warm = pos < WARM;
    *reset = pos == 0 || pos == WARM;
    index_in_pass = *warm ? pos : pos - WARM;
    if (*reset) begin_pass((checksum % ARMS + (pass < ARMS ? pass : RUNS-1-pass)) % ARMS);
    return samples + index_in_pass * BLOCK_BYTES;
}
#endif
