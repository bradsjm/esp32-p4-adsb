// Compile only the requested spike into a private copy of modes.c.
#ifndef LEVEL
#define LEVEL 75
#endif

#ifdef COUNT
// Count preambles that pass the two gates and payload attempts separately.
unsigned floors, peaks, slices;
#endif

// Fold all three bytes and probe four neighboring slots without more RAM.
static inline unsigned slot_for(modes_t *s, uint32_t key)
{
#ifdef CACHE
    // Use the high byte of the wrapped product as the home slot.
    unsigned home = (key * 2654435769u) >> 24, oldest = home;
    for (unsigned j = 0; j < 4; j++) {
        // Reuse the oldest slot only if there is no full-key match.
        unsigned i = (home + j) & 255;
        if (s->address[i] == key) return i;
        if (s->expires[i] < s->expires[oldest]) oldest = i;
    }
    return oldest;
#else
    return key & 255;
#endif
}

// Require a live, independently confirmed address before attempting repair.
static inline bool known(modes_t *s, uint32_t key)
{
    // Check the full key even after a probe miss.
    unsigned i = slot_for(s, key);
    return key && s->address[i] == key && s->expires[i] > s->next;
}

#ifdef REPAIR
// Pack each 24-bit syndrome and its bit index into one word.
static uint32_t lookup[256];
#ifdef DOUBLE
// Retain syndromes for a bounded two-error search without a pair table.
static uint32_t single[112];
#endif

// Build the table once before timed work, excluding the DF and address fields.
void prepare(void)
{
    // Advance from the last parity bit toward the first data bit.
    unsigned v = 1;
    for (int bit = 111; bit >= 5; --bit) {
        if (bit >= 32 || bit < 8) {
            // Resolve collisions with a short linear probe.
            unsigned i = (v * 2654435769u) >> 24;
            while (lookup[i]) i = (i + 1) & 255;
            lookup[i] = (v << 8) | bit;
#ifdef DOUBLE
            single[bit] = v;
#endif
        }
        v = ((v << 1) ^ ((v & 0x800000) ? 0xfff409 : 0)) & 0xffffff;
    }
}

// Return an eligible error location or zero on a miss.
static inline unsigned locate(unsigned v)
{
    // Match the entire syndrome before accepting a bit.
    unsigned i = (v * 2654435769u) >> 24;
    while (lookup[i]) {
        if (lookup[i] >> 8 == v) return lookup[i] & 255;
        i = (i + 1) & 255;
    }
    return 0;
}

// Correct only exact syndrome matches; never refresh cache evidence here.
static bool repair(uint8_t *msg, unsigned v)
{
    // Try the constant-space single-error path first.
    unsigned bit = locate(v);
#ifdef DOUBLE
    if (!bit) {
        for (unsigned j = 5; j < 111; j++) {
            if (!single[j]) continue;
            bit = locate(v ^ single[j]);
            if (bit > j) {
                msg[j >> 3] ^= 128 >> (j & 7);
                break;
            }
            bit = 0;
        }
    }
#endif
    if (!bit) return false;
    msg[bit >> 3] ^= 128 >> (bit & 7);
    return true;
}
#endif

#ifdef LEGACY
// Look for framing pulses 20.3 us apart before decoding the 1.45 us slots.
static inline void legacy(const uint8_t *m, uint64_t sample, modes_emit_t emit)
{
    if (m[1] < 20 || m[0] >= 20 || m[50] + m[51] < 35) return;
    m++;
    sample++;
    // Account for the two ticks by which a pulse exceeds a sample.
    unsigned power = m[0] + m[1];
    int phase = 25 - (int)(27 * m[0] / power);
    if (phase < 0) phase = 0;
    // Map each pulse into the two-byte Mode A code, including SPI.
    static const uint16_t mask[] = {0,0x10,0x1000,0x20,0x2000,0x40,0x4000,0,0x100,1,0x200,2,0x400,4,0,0,0,0x80,0,0};
    // Reject ambiguous levels and pulses in quiet slots.
    unsigned code = 0;
    for (unsigned j = 1; j < 20; j++) {
        // Each slot spans 87 ticks on a 60 MHz grid.
        unsigned k = (phase + 87 * j + 1) / 25, level = m[k] + m[k+1];
        // Require a quiet bin between slots to reject Mode S data pulses.
        if (m[k+2] * 3 > power) return;
        if (level * 3 < power) {
            if (j == 14) return;
        } else {
            if (3 * level < 2 * power || 2 * level > 3 * power || (!mask[j] && j != 14)) return;
            code |= mask[j];
        }
    }
    // Send to the benchmark sink only, not the firmware Beast encoder.
    uint8_t bytes[] = {code >> 8, code};
    if (code) emit(bytes, 2, sample * 5 + phase / 5, 0);
}
#endif
