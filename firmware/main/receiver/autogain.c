// Measure CU8 amplitudes on readsb's scale, independent of the demodulator.
#include "autogain.h"
#include <math.h>
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

#ifdef CONFIG_IDF_TARGET_ESP32P4
// Convert 16-pair blocks to readsb magnitudes while counting rail clips using ESP32-P4 PIE SIMD.
extern unsigned gain_mag_pie(const uint8_t *iq, uint16_t *dst, const uint16_t *table, unsigned blocks16);
// Sum 56 consecutive 16-bit magnitudes using ESP32-P4 PIE SIMD.
extern unsigned gain_sum56_pie(const uint16_t *p);
#endif

// Reference: wiedehopf/readsb e970d08b, demod_2400.c and readsb.c gainStatistics().
#include <string.h>

// Store one symmetric quadrant (32 KiB instead of 128 KiB) on the exact readsb amplitude scale.
static uint16_t magnitude[128 * 128];

// Convert CU8 pairs into 16-bit readsb magnitudes while counting rail-clipped pairs.
static unsigned convert_and_clip(const uint8_t *iq, uint16_t *dst, unsigned pairs)
{
    // Accumulate rail-clipped pairs across both PIE and scalar tail paths.
    unsigned clipped = 0;
#ifdef CONFIG_IDF_TARGET_ESP32P4
    // When iq is unaligned, leave at least 8 trailing pairs so the final aligned 16-byte load stays in bounds.
    const unsigned blocks16 = (((uintptr_t)iq & 15u) == 0u) ? (pairs >> 4) : (pairs >= 24u ? (pairs - 8u) >> 4 : 0u);
    if (blocks16) {
        clipped += gain_mag_pie(iq, dst, magnitude, blocks16);
        const unsigned done = blocks16 << 4;
        iq += done << 1;
        dst += done;
        pairs -= done;
    }
#endif
    for (unsigned j = 0; j < pairs; j++, iq += 2) {
        // Fold each channel into [0..127] and detect converter rails from the folded zero.
        const unsigned i_val = iq[0], q_val = iq[1];
        const unsigned fi = (i_val ^ -(i_val >> 7)) & 127u;
        const unsigned fq = (q_val ^ -(q_val >> 7)) & 127u;
        clipped += (fi == 0u || fq == 0u);
        dst[j] = magnitude[(fi << 7) | fq];
    }
    return clipped;
}

// Match the three magnitude comparisons in readsb's precheck_mask().
static inline bool precheck(const uint16_t *p)
{
    return p[1] > p[7] && p[12] > p[14] && p[12] > p[15];
}

// Sum 56 consecutive 16-bit magnitudes using PIE SIMD on ESP32-P4.
static inline unsigned sum56(const uint16_t *p)
{
#ifdef CONFIG_IDF_TARGET_ESP32P4
    return gain_sum56_pie(p);
#else
    unsigned sum = 0;
    for (int i = 0; i < 56; i++) sum += p[i];
    return sum;
#endif
}

// Record one accepted Mode S frame skip in sorted position order.
void gain_skip(gain_meter_t *m, uint64_t offset, uint8_t len)
{
    if (!len || offset >= GAIN_PAIRS + GAIN_TAIL) return;
    // Clamp offset to the bounded transfer-plus-tail range.
    const int16_t pos = (int16_t)offset;
    // Append directly in the common monotonic emission case.
    unsigned n = m->skip_count;
    if (!n || pos > m->skips[n - 1].pos) {
        if (n < GAIN_MAX_SKIPS) m->skips[m->skip_count++] = (gain_skip_t){.pos = pos, .len = len};
        return;
    }
    if (pos == m->skips[n - 1].pos) {
        m->skips[n - 1].len = len;
        return;
    }
    // Insert out-of-order repaired frames while preserving strict position ordering.
    unsigned i = n;
    while (i > 0 && m->skips[i - 1].pos > pos) i--;
    if (i > 0 && m->skips[i - 1].pos == pos) {
        m->skips[i - 1].len = len;
        return;
    }
    if (n >= GAIN_MAX_SKIPS) return;
    memmove(m->skips + i + 1, m->skips + i, (n - i) * sizeof(*m->skips));
    m->skips[i] = (gain_skip_t){.pos = pos, .len = len};
    m->skip_count++;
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
    m->counts.clipped += convert_and_clip(iq, m->mag + GAIN_TAIL, GAIN_PAIRS);
    // Track the next unprocessed skip entry as scan advances monotonically.
    unsigned si = 0;
    while (m->scan < GAIN_PAIRS) {
        if (m->scan >= m->next) {
            // Measure before the ten-position preamble check, including on quiet input.
            const unsigned sum = sum56(m->mag + m->scan);
            m->counts.low += 56 * (sum < 56u * 34u * 34u);
            m->counts.below_high += 56 * (sum < 56u * 36u * 36u);
            m->counts.loud += sum > 56u * 243u * 243u;
            m->levels[sum / (56u * 64u)]++;
            m->windows++;
            m->next = m->scan + 56;
        }
        // Advance scan to the exact first outer-loop position at or beyond limit.
        const int limit = m->next < GAIN_PAIRS ? m->next : GAIN_PAIRS;
        // Hold the active scan cursor while jumping skips and resolving ten-step phase.
        int s = m->scan;
        while (si < m->skip_count && m->skips[si].pos < s) si++;
        while (si < m->skip_count && m->skips[si].pos < limit) {
            // The scan visits every position before a skip and jumps past the accepted frame.
            s = m->skips[si].pos + 1 + m->skips[si].len;
            while (si < m->skip_count && m->skips[si].pos < s) si++;
            if (s >= limit) break;
        }
        if (s < limit) {
            // Find the last precheck hit before limit to determine the exact ten-step phase.
            int h = limit - 1;
            while (h >= s && !precheck(m->mag + h)) h--;
            // Locate the start of the trailing run of consecutive precheck misses.
            const int base = h >= s ? h + 1 : s;
            if (base == limit) {
                s = limit;
            } else {
                // Step by ten from base until the ten-position window reaches or crosses limit.
                const int end = (limit - 1 - (limit - 1 - base) % 10) + 10;
                s = limit;
                while (s < end) {
                    const int at = s++;
                    if (si < m->skip_count && m->skips[si].pos == at) {
                        s += m->skips[si].len;
                        break;
                    }
                    if (precheck(m->mag + at)) break;
                }
            }
        }
        m->scan = s;
    }
    memcpy(m->mag, m->mag + GAIN_PAIRS, GAIN_TAIL * sizeof(*m->mag));
    // Retain only skips located in the trailing overlap for the next transfer.
    unsigned kept = 0;
    for (unsigned i = 0; i < m->skip_count; i++) {
        if (m->skips[i].pos >= GAIN_PAIRS) {
            m->skips[kept++] = (gain_skip_t){
                .pos = (int16_t)(m->skips[i].pos - GAIN_PAIRS),
                .len = m->skips[i].len,
            };
        }
    }
    m->skip_count = kept;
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
