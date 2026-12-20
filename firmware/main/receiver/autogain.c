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

// Reference: wiedehopf/readsb e970d08b, demod_2400.c and readsb.c gainStatistics().
#include <string.h>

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
    m->counts.clipped += count_clipped(iq, GAIN_PAIRS);
    for (unsigned j = 0; j < GAIN_PAIRS; j++) {
        // Fold both axes into the stored quadrant.
        const unsigned i = iq[2*j], q = iq[2*j+1];
        m->mag[GAIN_TAIL+j] = magnitude[(((i ^ -(i >> 7)) & 127u) << 7) | ((q ^ -(q >> 7)) & 127u)];
    }
    while (m->scan < GAIN_PAIRS) {
        if (m->scan >= m->next) {
            // Measure before the ten-position preamble check, including on quiet input.
            unsigned sum = 0;
            for (int i = 0; i < 56; i++) sum += m->mag[m->scan+i];
            m->counts.low += 56 * (sum < 56u * 34u * 34u);
            m->counts.below_high += 56 * (sum < 56u * 36u * 36u);
            m->counts.loud += sum > 56u * 243u * 243u;
            m->levels[sum / (56u * 64u)]++;
            m->windows++;
            m->next = m->scan + 56;
        }
        // Use the P4 decoder's accepted frame positions instead of decoding a second time.
        const int end = m->scan + 10;
        while (m->scan < end) {
            // Advance through the first precheck hit, or all ten positions on a miss.
            const int at = m->scan++;
            // A short or long accepted frame skips twice its bit count.
            if (m->skip[at]) {
                m->scan += m->skip[at];
                break;
            }
            // Match the three comparisons in readsb's precheck_mask().
            const uint16_t *p = m->mag + at;
            if (p[1] > p[7] && p[12] > p[14] && p[12] > p[15]) break;
        }
    }
    memcpy(m->mag, m->mag + GAIN_PAIRS, GAIN_TAIL * sizeof(*m->mag));
    memcpy(m->skip, m->skip + GAIN_PAIRS, GAIN_TAIL);
    memset(m->skip + GAIN_TAIL, 0, GAIN_PAIRS);
    m->pairs += GAIN_PAIRS;
    if (m->pairs % GAIN_BUFFER_PAIRS == 0) {
        m->scan = m->next = 0;
    } else {
        m->scan -= GAIN_PAIRS;
        m->next -= GAIN_PAIRS;
    }
    if (m->pairs < GAIN_SAMPLES) return false;
    // Keep the diagnostic median independent of the two noise percentages.
    unsigned seen = 0, bin = 0;
    while (seen + m->levels[bin] < (m->windows + 1) / 2) seen += m->levels[bin++];
    m->counts.median = bin * 64u + 32u;
    *completed = m->counts;
    m->pairs = m->windows = 0;
    m->counts = (gain_counts_t){0};
    memset(m->levels, 0, sizeof(m->levels));
    return true;
}

int gain_decide(gain_policy_t *p, gain_counts_t c, const int *steps, int count,
                int current, int64_t now_us, gain_reason_t *reason)
{
    // Consume one startup multiplier even when no adjustment is possible.
    const int startup = p->startup;
    p->startup /= 2;
    // Strong signals take priority over either noise threshold.
    *reason = GAIN_HOLD;
    if (c.loud || c.below_high * 100 < GAIN_SAMPLES) {
        p->lower = c.loud > 5 && !startup ? 2 : 1;
        if (c.loud) p->rebound += p->lower;
        *reason = c.loud > 5 ? GAIN_SEVERE : c.loud ? GAIN_LOUD : GAIN_NOISY;
    } else if (c.low * 100 > 5 * GAIN_SAMPLES) {
        if (startup || p->slow_rise >= 30 || (p->rebound > 1 && p->slow_rise >= 3)) {
            p->slow_rise = 0;
            p->raise = true;
            if (p->rebound > 0) {
                p->rebound *= 0.95f;
                p->rebound -= 1;
            }
        } else p->slow_rise++;
    }
    if (p->raise && current == 496 && now_us < p->next_agc_us) return current;
    if (!p->lower && !p->raise) return current;
    if (!p->lower) *reason = GAIN_QUIET;
    // Apply both pending directions before clamping, as in rtlsdrSetGain().
    int index = 0;
    while (index < count && steps[index] != current) index++;
    // readsb uses the current index, not a fixed dB increment.
    const int delta = ((int)p->raise - p->lower) * (startup ? startup : 1);
    p->raise = false;
    p->lower = 0;
    if (index == count) return current;
    index += delta;
    if (index < 0) index = 0;
    if (index >= count) index = count - 1;
    // The default minimum is 0 dB. A move below it is rejected, not rounded up.
    const int target = steps[index] < 0 ? current : steps[index];
    if (target == GAIN_AGC) p->next_agc_us = now_us + 30000000;
    return target;
}
