// Measure CU8 amplitudes on readsb's scale, independent of the demodulator.
#include "autogain.h"
#include <math.h>
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

#ifdef CONFIG_IDF_TARGET_ESP32P4
// Count rail-clipped CU8 pairs 16 at a time using ESP32-P4 PIE 128-bit SIMD.
extern unsigned gain_clip_pie(const uint8_t *iq, unsigned blocks16);
#endif

// Sample every 4th 56-pair window (5,358 windows per 0.5 s) while counting rail clips on all pairs.
#define GAIN_STRIDE 4u
// Total windows per half-second interval (56 * 21,429 = 1,200,024 pairs).
#define GAIN_INTERVAL_WINDOWS 21429u
// Number of sampled windows per interval (indices 0, 4, 8, ..., 21428).
#define GAIN_SAMPLED_WINDOWS ((GAIN_INTERVAL_WINDOWS + GAIN_STRIDE - 1u) / GAIN_STRIDE)
// Median rank among the sampled windows.
#define GAIN_MEDIAN_RANK ((GAIN_SAMPLED_WINDOWS + 1u) / 2u)

// Store one symmetric quadrant (32 KiB instead of 128 KiB) on the exact readsb amplitude scale.
static uint16_t magnitude[128 * 128];

// Count pairs where either converter channel hits a rail (0 or 255).
static unsigned count_clipped(const uint8_t *iq, unsigned pairs)
{
    unsigned clipped = 0;
#ifdef CONFIG_IDF_TARGET_ESP32P4
    // When iq is unaligned, leave at least 8 trailing pairs so the final aligned 16-byte load stays in bounds.
    const unsigned blocks16 = (((uintptr_t)iq & 15u) == 0u) ? (pairs >> 4) : (pairs >= 24u ? (pairs - 8u) >> 4 : 0u);
    if (blocks16) {
        clipped += gain_clip_pie(iq, blocks16);
        const unsigned done = blocks16 << 4;
        iq += done << 1;
        pairs -= done;
    }
#endif
    for (unsigned j = 0; j < pairs; j++, iq += 2) {
        const unsigned i_val = iq[0], q_val = iq[1];
        clipped += (i_val == 0u || i_val == 255u || q_val == 0u || q_val == 255u);
    }
    return clipped;
}

// Build the symmetric 32 KiB quadrant table once before starting USB capture.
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
            // Store full scale directly for rails because clipping is counted independently.
            magnitude[(i << 7) | q] = (i && q) ? (uint16_t)(scaled + 0.5f) : 65535u;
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
        // Count rail clipping exactly up to the current interval boundary in one fast vector pass.
        const unsigned interval_left = (GAIN_INTERVAL_WINDOWS - m->windows) * 56u - m->pairs;
        const unsigned chunk = left < interval_left ? left : interval_left;
        m->counts.clipped += count_clipped(iq, chunk);
        unsigned rem = chunk;
        while (rem) {
            // Finish the current 56-pair window before starting another.
            const unsigned n = rem < 56u - m->pairs ? rem : 56u - m->pairs;
            if ((m->windows & (GAIN_STRIDE - 1u)) == 0u) {
                // Accumulate the exact readsb amplitude on every 4th window.
                unsigned sum = m->sum;
                for (unsigned j = 0; j < n; j++) {
                    const unsigned iv = iq[2u * j], qv = iq[2u * j + 1u];
                    // Fold [0..255] symmetrically into [0..127] without branches.
                    const unsigned fi = (iv ^ -(iv >> 7)) & 127u;
                    const unsigned fq = (qv ^ -(qv >> 7)) & 127u;
                    sum += magnitude[(fi << 7) | fq];
                }
                m->sum = sum;
            }
            iq += n * 2u;
            rem -= n;
            m->pairs += n;
            if (m->pairs < 56u) break;
            if ((m->windows & (GAIN_STRIDE - 1u)) == 0u) {
                const unsigned sum = m->sum;
                m->levels[sum / (56u * 64u)]++;
                m->counts.low += (sum < 56u * 34u * 34u) ? GAIN_STRIDE : 0u;
                m->counts.below_high += (sum < 56u * 36u * 36u) ? GAIN_STRIDE : 0u;
                m->counts.loud += (sum > 56u * 243u * 243u) ? GAIN_STRIDE : 0u;
            }
            m->sum = m->pairs = 0;
            if (++m->windows == GAIN_INTERVAL_WINDOWS) {
                // Select the bin containing the median sampled window and report its midpoint.
                unsigned seen = 0, bin = 0;
                while (seen + m->levels[bin] < GAIN_MEDIAN_RANK) seen += m->levels[bin++];
                m->counts.median = bin * 64u + 32u;
                *completed = m->counts;
                ready = true;
                *m = (gain_meter_t){0};
            }
        }
        left -= chunk;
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
