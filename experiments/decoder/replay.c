// Replay identical CU8 blocks and report exact frames outside the timed region.
#include "modes.h"
#include <stdio.h>
#include <time.h>

// Keep the input and state out of the worker stack.
static uint8_t iq[8 << 20];
static modes_t decoder;
// Consume each result even when printing is disabled.
static volatile unsigned frames;
static int show = 1;
#ifdef REPAIR
// Prepare syndrome indexes outside the measured loop.
void prepare(void);
#endif
#ifdef COUNT
// Collect detector work for the first pass only.
extern unsigned floors, peaks, slices;
#endif

// Preserve duplicates, including false positives, for comparison with the oracle.
static void capture(const uint8_t *msg, size_t n, uint64_t ticks, uint8_t signal)
{
    frames++;
    if (!show) return;
    printf("%llu ", (unsigned long long)ticks);
    for (size_t i = 0; i < n; ++i) printf("%02x", msg[i]);
    puts("");
}

// Use the receiver block size and drain the final partial window.
static void replay(size_t n)
{
    modes_reset(&decoder);
    for (size_t i = 0; i < n; i += 16384)
        modes_feed(&decoder, iq + i, (n-i > 16384 ? 16384 : n-i)/2, capture);
    modes_feed(&decoder, NULL, 0, capture);
}

// Report CPU nanoseconds per complex sample for seven independent batches.
int main(void)
{
    // Reject short, odd or oversized inputs rather than timing a prefix.
    size_t n = fread(iq, 1, sizeof iq, stdin);
    if (!n || n % 2 || !feof(stdin) || ferror(stdin)) return 2;
#ifdef REPAIR
    prepare();
#endif
    replay(n);
    show = 0;
#ifdef COUNT
    fprintf(stderr, "%u/%u/%u ", floors, peaks, slices);
#endif
    for (int j = 0; j < 7; ++j) {
        // Amortize clock resolution over at least two million pairs.
        unsigned repeats = 1 + 4000000 / n;
        clock_t start = clock();
        for (unsigned k = 0; k < repeats; k++) replay(n);
        fprintf(stderr, "%.3f ", (clock() - start) * 1e9 / CLOCKS_PER_SEC / (n / 2) / repeats);
    }
    return 0;
}
