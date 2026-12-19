// Include in the isolated decoder worker only. The normal application never links this file.
#include <stdatomic.h>
#include <stdio.h>
#include "cJSON.h"
#include "trials.inc"

// Keep 16 MiB of one continuous live capture in external RAM.
enum { BLOCKS = 1024, CHUNK = 16, N = sizeof(runners)/sizeof(runners[0]), RUNS = 2*N };
// Allocate in 256 KiB chunks before starting the decoder.
static uint8_t *samples[BLOCKS / CHUNK];
// Publish each completed row once, after the worker has stopped modifying it.
static atomic_int published_rows;
// Report wall time for the call, including interrupts and the counting sink.
typedef struct {
    // Count exact decoder callbacks, not tracked aircraft.
    unsigned total, es, air, ac, hash;
    // Retain a 100 us histogram, the worst block and deadline misses.
    unsigned us, peak, late, histogram[41];
} result_t;
// Never reuse a row while the HTTP server can see it.
static result_t rows[RUNS];
// Only the core 1 worker assigns this pointer and calls the sink.
static result_t *active_row;

// Prepare fixed tables and capture storage without touching receiver settings.
static void bench_init(void)
{
    prepare_tables();
    for (unsigned i = 0; i < BLOCKS/CHUNK; ++i) {
        samples[i] = heap_caps_malloc(CHUNK * BLOCK_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!samples[i]) {
            published_rows = -1;
            return;
        }
    }
}

// Consume replay frames only here. Do not queue or forward any bytes.
static void tally(const uint8_t *msg, size_t length, uint64_t ticks, uint8_t signal)
{
    // Separate the two-byte legacy output from the Mode S formats.
    unsigned df = length == 2 ? 32 : msg[0] >> 3;
    active_row->total++;
    active_row->es += df == 17 || df == 18;
    active_row->air += df == 0 || df == 16;
    active_row->ac += df == 32;
    // A repeatability check, not a correctness oracle.
    for (unsigned i = 0; i < length; i++) active_row->hash = 33u * active_row->hash + msg[i];
}

// Pace replay with actual USB transfers so queue loss remains observable.
static void bench_feed(modes_t *s, const uint8_t *iq, bool discontinuity)
{
    // Discard the first 1024 blocks, capture the next 1024, then replay forward and backward.
    static unsigned progress;
    // Stop the experiment, but not normal reception, if continuity breaks.
    if (discontinuity && progress > BLOCKS && progress < (RUNS + 2)*BLOCKS) published_rows = -2;
    if (published_rows < 0 || progress < BLOCKS || progress >= (RUNS+2)*BLOCKS) {
        if (progress < BLOCKS) progress++;
        modes_feed(s, iq, BLOCK_BYTES/2, count_frame);
        return;
    }
    // Reuse the same external memory and block order in every timed run.
    unsigned index = progress++ % BLOCKS;
    uint8_t *block = samples[index/CHUNK] + (index%CHUNK)*BLOCK_BYTES;
    if (progress <= 2*BLOCKS) {
        memcpy(block, iq, BLOCK_BYTES);
        modes_feed(s, iq, BLOCK_BYTES/2, count_frame);
        return;
    }
    // Start each pass with the same empty cache and no preceding samples.
    unsigned row = (progress-1)/BLOCKS - 2;
    unsigned variant = row < N ? row : RUNS-1-row;
    if (!index) {
        // Retain only the continuous USB clock for the outer worker's gap checks.
        uint64_t first = s->received;
        modes_reset(s);
        s->received = s->next = first;
        active_row = &rows[row];
    }
    // Exclude the synthetic boundary reset and stats publication from call time.
    int64_t start_us = esp_timer_get_time();
    runners[variant](s, block, BLOCK_BYTES/2, tally);
    unsigned us = esp_timer_get_time() - start_us;
    active_row->us += us;
    active_row->late += us > 3413;
    if (us > active_row->peak) active_row->peak = us;
    active_row->histogram[us < 4000 ? us/100 : 40]++;
    if (index == BLOCKS-1) {
        runners[variant](s, NULL, 0, tally);
        published_rows = row+1;
        if (row == RUNS-1) modes_reset(s);
    }
}

// Export only immutable aggregates through the existing info document.
void bench_report(cJSON *doc)
{
    // Acquire the number of rows before dereferencing published results.
    int count = published_rows;
    cJSON_AddNumberToObject(doc, "bench_count", count);
    cJSON *table = cJSON_AddArrayToObject(doc, "bench");
    if (!table) return;
    for (int j = 0; j < count; j++) {
        // Bound the 99th percentile by the top of its bin. Zero denotes overflow.
        const result_t *r = &rows[j];
        unsigned p99 = 0, cumulative = 0;
        for (unsigned i = 0; i < 40; ++i) {
            cumulative += r->histogram[i];
            if (100*cumulative >= 99*BLOCKS) { p99 = (i+1)*100; break; }
        }
        // Use a single compact row to limit management heap use.
        char line[144];
        snprintf(line, sizeof line, "%u,%u,%u,%u,%u,%u,%u,%u,%u", r->total, r->es, r->air,
                 r->ac, r->hash, r->us, p99, r->peak, r->late);
        cJSON_AddItemToArray(table, cJSON_CreateString(line));
    }
}
