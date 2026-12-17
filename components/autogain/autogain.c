// Measure CU8 amplitudes on readsb's scale, independent of the demodulator.
#include "autogain.h"
#include <math.h>

// Index aligned CU8 pairs directly, avoiding two dependent folding lookups.
static uint16_t magnitude[65536];

// Build the symmetric table once before starting USB capture.
void gain_init(void)
{
    for (unsigned i = 0; i < 128; i++) {
        // Match readsb's float rounding before adding the squares.
        const float x = (i - 127.5f) / 127.5f;
        for (unsigned q = 0; q < 128; q++) {
            // Normalize the quadrature component about the half-code midpoint.
            const float y = (q - 127.5f) / 127.5f;
            // Round each product independently even on targets with fused multiply-add.
            volatile float xx = x * x, yy = y * y;
            // Match the independent multiply and add in the reference conversion.
            volatile float scaled = sqrtf(fminf(1.0f, xx + yy)) * 65535.0f;
            // Zero cannot occur at a half-code center. Reserve it for either rail, always full scale.
            const uint16_t value = i && q ? scaled + 0.5f : 0;
            magnitude[i * 256 + q] = magnitude[i * 256 + 255 - q] = value;
            magnitude[(255 - i) * 256 + q] = magnitude[(255 - i) * 256 + 255 - q] = value;
        }
    }
}

bool gain_measure(gain_meter_t *m, const uint8_t *iq, gain_counts_t *completed)
{
    // An interval is longer than one transfer, so at most one result is ready.
    bool ready = false;
    // Each transfer contains 8192 complex samples, never mirrored decoder overlap.
    unsigned left = 8192;
    while (left) {
        // Finish the previous window before starting another.
        const unsigned n = left < 56 - m->pairs ? left : 56 - m->pairs;
        // A complete window fits in 22 bits.
        unsigned sum = m->sum;
        // Count a pair once even when both converter channels hit a rail.
        unsigned clipped = 0;
        // Both 8192 and 56 are multiples of eight, including the split at a block boundary.
        for (unsigned j = 0; j < n; j += 8) {
            // Load independent indices together to hide the table lookup latency.
            uint16_t pairs[8];
            __builtin_memcpy(pairs, __builtin_assume_aligned(iq + 2*j, 2), sizeof(pairs));
            #pragma GCC unroll 8
            for (unsigned k = 0; k < 8; k++) {
                // The zero sentinel identifies a rail without reading the pair again.
                const unsigned value = magnitude[pairs[k]];
                sum += value;
                clipped += value == 0;
            }
        }
        // Restore the exact amplitude before saving a partial sum or applying thresholds.
        sum += clipped * 65535u;
        m->counts.clipped += clipped;
        iq += n * 2;
        left -= n;
        m->pairs += n;
        if (m->pairs < 56) {
            m->sum = sum;
            break;
        }
        m->sum = m->pairs = 0;
        m->levels[sum / (56 * 64)]++;
        m->counts.low += sum < 56 * 34 * 34;
        m->counts.below_high += sum < 56 * 36 * 36;
        m->counts.loud += sum > 56 * 243 * 243;
        if (++m->windows == 21429) {
            // Select the bin containing the 10,715th ordered window and report its midpoint.
            unsigned seen = 0, bin = 0;
            while (seen + m->levels[bin] < 10715) seen += m->levels[bin++];
            m->counts.median = bin * 64 + 32;
            *completed = m->counts;
            ready = true;
            *m = (gain_meter_t){0};
        }
    }
    return ready;
}

gain_reason_t gain_decide(gain_policy_t *p, gain_counts_t c)
{
    // Escalate overload immediately, even when most other windows are quiet.
    const bool startup = p->startup != 0;
    if (startup) p->startup--;
    if (c.loud || c.below_high <= 214 || c.low < 1072) {
        p->quiet = 0;
        if (c.loud) return c.loud > 5 ? GAIN_SEVERE : GAIN_LOUD;
        return c.below_high <= 214 ? GAIN_NOISY : GAIN_HOLD;
    }
    if (startup || ++p->quiet >= (p->credit > 1 ? 3U : 30U)) {
        p->quiet = 0;
        return GAIN_QUIET;
    }
    return GAIN_HOLD;
}

void gain_applied(gain_policy_t *p, gain_reason_t reason, unsigned steps)
{
    if ((reason == GAIN_LOUD || reason == GAIN_SEVERE) && p->credit + 1 < steps) p->credit++;
    if (reason == GAIN_QUIET && p->credit) p->credit--;
}
