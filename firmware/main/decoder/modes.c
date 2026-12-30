// Decode Mode S at 2.4 million CU8 pairs per second with separate experimental output.
#include "modes.h"
#include <stdbool.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

#ifdef CONFIG_IDF_TARGET_ESP32P4
// Convert blocks of 16 CU8 pairs into mirrored magnitudes using ESP32-P4 PIE 128-bit SIMD.
extern void modes_mag_pie(const uint8_t *iq, uint8_t *out, unsigned blocks16);
// Fast-forward pulse_floor() scanning 8 offsets at a time using ESP32-P4 PIE 128-bit SIMD.
extern const uint8_t *modes_scan_pie(const uint8_t *p, const uint8_t *end);
#endif

// Convert one CU8 pair to an approximate magnitude using branchless scalar integer math.
static inline uint8_t mag_scalar(uint8_t i_val, uint8_t q_val)
{
    // Center both unsigned components before rectification.
    const int x = abs((int)i_val - 128), y = abs((int)q_val - 128);
    // Compute min and max branchlessly so random I/Q noise never mispredicts.
    const int diff = x - y;
    // Sign mask is -1 when x < y and 0 when x >= y.
    const int select = diff & (diff >> 31);
    // Select the larger and smaller components with identical integer rounding.
    const int high = x - select, low = y + select;
    return (uint8_t)(high + ((3 * low) >> 3));
}

// Convert a batch of CU8 pairs into mirrored magnitudes, using ESP32-P4 PIE SIMD when available.
static inline void convert_magnitudes(const uint8_t *iq, uint8_t *out, unsigned room)
{
#ifdef CONFIG_IDF_TARGET_ESP32P4
    // Align the output pointer to 16 bytes so both out and out + 512 satisfy 128-bit PIE stores.
    unsigned lead = (16u - ((uintptr_t)out & 15u)) & 15u;
    if (lead > room) lead = room;
    for (unsigned j = 0; j < lead; j++, iq += 2, out++)
        out[0] = out[512] = mag_scalar(iq[0], iq[1]);
    room -= lead;
    // When iq is unaligned, leave at least 8 trailing pairs so the final aligned 16-byte load stays in bounds.
    const unsigned blocks16 = (((uintptr_t)iq & 15u) == 0u) ? (room >> 4) : (room >= 24u ? (room - 8u) >> 4 : 0u);
    if (blocks16) {
        modes_mag_pie(iq, out, blocks16);
        const unsigned done = blocks16 << 4;
        iq += done << 1;
        out += done;
        room -= done;
    }
#endif
    // Process any remaining samples with the branchless scalar loop.
    #pragma GCC unroll 4
    for (unsigned j = 0; j < room; j++, iq += 2, out++)
        out[0] = out[512] = mag_scalar(iq[0], iq[1]);
}

// Invalidate overlap, timestamps and address-parity evidence together.
void modes_reset(modes_t *s)
{
    memset(s, 0, sizeof(*s));
}

// Attribute one accepted reply without changing the normal callback.
static inline void credit(modes_t *s, unsigned option, const uint8_t *msg, unsigned length)
{
    // Each successful path returns exactly one bit.
    unsigned index = __builtin_ctz(option);
    s->credits.counts[index]++;
    if (length == 14 && (msg[0] >> 3 == 17 || msg[0] >> 3 == 18)) s->credits.es_counts[index]++;
}

// Fold all three bytes and probe four neighboring slots in the supplementary table.
static inline unsigned slot_for(modes_t *s, uint32_t key)
{
    // Use the high byte of the wrapped product as the home slot.
    unsigned home = (key * 2654435769u) >> 24, oldest = home;
    for (unsigned j = 0; j < 4; j++) {
        // Reuse the oldest slot only if there is no full-key match.
        unsigned i = (home + j) & 255;
        if (s->keys[i] == key) return i;
        if (s->until[i] < s->until[oldest]) oldest = i;
    }
    return oldest;
}

// Require a live, independently confirmed address before attempting repair.
static inline bool known(modes_t *s, uint32_t key, unsigned mask)
{
    // Check the full key even after a probe miss.
    if (key && s->address[key & 255] == key && s->expires[key & 255] > s->next) return true;
    if (!(mask & MODES_CACHE)) return false;
    // Search the supplementary table only after a direct miss.
    unsigned i = slot_for(s, key);
    return key && s->keys[i] == key && s->until[i] > s->next;
}

// Pack each 24-bit syndrome and its bit index into one word.
static uint32_t lookup[256];

// Retain syndromes for a bounded two-error search without a pair table.
static uint32_t single[112];

// Pack each byte's eight generator shifts into one table entry for the parity loop.
static uint32_t parity_table[256];

// Mark the DF types that valid() can ever accept, as one bit per DF value.
static const uint32_t df_ok = (1u << 0) | (1u << 4) | (1u << 5) | (1u << 11) | (1u << 16) |
                              (1u << 17) | (1u << 18) | (1u << 20) | (1u << 21);

// Build the table once before timed work, excluding the DF and address fields.
void modes_prepare(void)
{
    // Build each byte entry by pushing its top byte through eight generator shifts.
    for (unsigned i = 0; i < 256; i++) {
        // Place the byte in the high byte where the bit loop consumes it.
        uint32_t crc = i << 16;
        for (unsigned b = 0; b < 8; b++)
            crc = ((crc << 1) ^ ((crc & 0x800000) ? 0xfff409 : 0)) & 0xffffff;
        parity_table[i] = crc;
    }
    if (single[111]) return;
    // Advance from the last parity bit toward the first data bit.
    unsigned v = 1;
    for (int bit = 111; bit >= 5; --bit) {
        if (bit >= 32 || bit < 8) {
            // Resolve collisions with a short linear probe.
            unsigned i = (v * 2654435769u) >> 24;
            while (lookup[i]) i = (i + 1) & 255;
            lookup[i] = (v << 8) | bit;
            single[bit] = v;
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
static unsigned repair(uint8_t *msg, unsigned v, unsigned mask)
{
    // Try the constant-space single-error path first.
    unsigned bit = locate(v);
    // Classify the repair before probing a second syndrome.
    unsigned kind = bit ? MODES_ONE : MODES_TWO;

    if (!bit && (mask & MODES_TWO)) {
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

    if (!bit) return false;
    msg[bit >> 3] ^= 128 >> (bit & 7);
    return kind;
}

// Look for framing pulses 20.3 us apart before decoding the 1.45 us slots.
static inline void legacy(modes_t *s, const uint8_t *m, uint64_t sample)
{
    if (m[1] < 20 || m[0] >= 20 || m[50] + m[51] < 35) return;
    m++;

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
    // Keep legacy replies outside the normal Mode S stream.
    uint8_t bytes[] = {code >> 8, code};
    if (!code) return;
    credit(s, MODES_AC, bytes, 2);
    if (s->experimental) {
        // Convert the F1 leading edge from the 60 MHz slot grid to the Beast clock.
        const uint64_t ticks = (5 * (sample + 1) + phase / 5) & 0xffffffffffffULL;
        // Estimate F1 amplitude from its 27 ticks integrated over 25-tick bins.
        const unsigned signal = (power * 25 * 255 + 27 * 64) / (27 * 128);
        s->experimental(bytes, 2, ticks, signal > 255 ? 255 : signal);
    }
}

// Calculate the syndrome without changing address evidence.
static unsigned parity(const uint8_t *msg, unsigned length)
{
    // Divide by the Mode S generator, retaining the 24-bit syndrome.
    uint32_t syndrome = 0;
    // Process one byte per table step, most significant byte first.
    for (unsigned j = 0; j < length - 3; j++)
        syndrome = ((syndrome << 8) & 0xffffff) ^ parity_table[((syndrome >> 16) ^ msg[j]) & 255];
    syndrome ^= (msg[length-3] << 16) | (msg[length-2] << 8) | msg[length-1];
    return syndrome;
}

// Validate ordinary replies before considering any repair.
static inline __attribute__((always_inline)) bool valid(modes_t *s, const uint8_t *msg, unsigned length, unsigned mask, unsigned *option)
{
    // Use the full syndrome even for address parity.
    unsigned syndrome = parity(msg, length);
    const unsigned df = msg[0] >> 3;
    // Only independently validated ICAO broadcasts can seed address parity.
    const uint32_t address = (msg[1] << 16) | (msg[2] << 8) | msg[3];
    if ((mask & MODES_AIR) && (df == 0 || df == 16) && known(s, syndrome, mask)) {
        *option = MODES_AIR;
        return true;
    }
    if (df == 4 || df == 5 || df == 20 || df == 21) {
        // A collision evicts an old key rather than accepting a partial match.
        const unsigned slot = syndrome & 255;
        if (syndrome && s->address[slot] == syndrome && s->expires[slot] > s->next) return true;
        if (!(mask & MODES_CACHE) || !known(s, syndrome, mask)) return false;
        *option = MODES_CACHE;
        return true;
    }
    if (df == 11) {
        if (syndrome > 79) return false;
    } else if (syndrome || (df != 17 && df != 18)) return false;
    if (!syndrome && address && address != 0xffffff && (df != 18 || !(msg[0] & 7))) {
        if (mask & MODES_CACHE) {
            // Insert clean evidence in both tables.
            unsigned i = slot_for(s, address);
            s->keys[i] = address;
            s->until[i] = s->next + 60ULL * 2400000;
        }
        s->address[address & 255] = address;
        s->expires[address & 255] = s->next + 60ULL * 2400000;
    }
    return true;
}

// Reject ordinary noise before calling the phase search.
static inline unsigned pulse_floor(const uint8_t *m)
{
    // Compare the four pulse regions against six quiet samples.
    const unsigned quiet = m[5] + m[6] + m[7] + m[14] + m[16] + m[18];
    if (3 * (m[0] + m[1]) <= quiet + 12 || 3 * m[3] <= quiet / 2 + 6 ||
        3 * m[9] <= quiet / 2 + 6 || 3 * (m[11] + m[12]) <= quiet + 12) return 0;
    return quiet / 6 + 1;
}

// Match the four six-tick pulses integrated over five-tick sample bins.
static int preamble(const uint8_t *m, int floor, unsigned *strength, bool weak)
{
    // Normalize the correlation using the energy of each template.
    static const unsigned energy[] = {88, 86, 90, 90, 86};
    // Expand the fixed 19-bin energy sum to avoid a loop in each candidate.
    unsigned power = 0;
    // Sum the energy of all preamble bins, including trailing quiet bins.
    #pragma GCC unroll 19
    for (int j = 0; j < 19; j++) {
        // Keep the difference signed for samples below the floor.
        const int v = m[j] - floor;
        power += v * v;
    }
    // Pulses two and three have the same sampling phase, six bins apart.
    const int a = m[2] + m[8], b = m[3] + m[9], c = m[4] + m[10];
    // Each phase advances one tick from bin zero to one and eleven to twelve.
    const int base = 5*m[0] + m[1] + 5*m[11] - 24*floor;
    // The last pulse first straddles bins ten and eleven, then eleven and twelve.
    const int step = m[1] - m[0] + m[12] - m[11];
    // These are the five exact template dot products, including edge bins.
    const int dots[] = {
        base + 3*a + 3*b + m[10],
        base + step + 2*a + 4*b + m[11],
        base + 2*step + a + 5*b + m[11],
        base + 3*step + 5*b + c + m[11],
        base + 4*step + 4*b + 2*c + m[11]
    };
    // Require squared correlation above 75 percent.
    unsigned best = weak ? power * 65 / 100 : power * 3 / 4;
    // Bound every phase by the largest positive dot and smallest template energy.
    int upper = dots[0];
    // A nonpositive dot cannot represent a pulse train.
    for (int k = 1; k < 5; k++) if (dots[k] > upper) upper = dots[k];
    // Integer scores must reach best + 1, even when the division rounds down.
    if (upper <= 0 || (unsigned)(upper * upper) < 86u * (best + 1)) return -1;
    // Reject all phases if none clear the threshold.
    int phase = -1;
    // Search the five distinct alignments of a 12 MHz clock.
    #pragma GCC unroll 5
    for (int p = 0; p < 5; p++) {
        // A negative correlation cannot indicate a pulse train.
        const int dot = dots[p];
        if (dot <= 0) continue;
        // The largest possible dot product is 24 times 255.
        const unsigned score = (unsigned)(dot * dot) / energy[p];
        if (score > best) { phase = p; best = score; }
    }
    *strength = best;
    return phase;
}

// Integrate one six-tick half-bit across at most two five-tick samples.
static inline unsigned half_bit(const uint8_t *m, unsigned tick)
{
    // Weight each magnitude by the number of overlapping ticks.
    const unsigned offset = tick % 5;
    return (5 - offset) * m[tick / 5] + (1 + offset) * m[tick / 5 + 1];
}

// Slice a fresh message at one timing offset. Only the primary pass can accept overlaid parity.
static unsigned slice(modes_t *s, const uint8_t *m, int phase, bool retry, uint8_t msg[14], bool header)
{
    // The shortest frame is 56 bits. The first bit selects the full length.
    unsigned length = 7;
    memset(msg, 0, 14);
    // Slice one bit every twelve ticks after the eight-microsecond preamble.
    for (unsigned bit = 0; bit < length * 8; bit++) {
        // Require the full half-bit pair, including the last partially occupied bin.
        const unsigned tick = 96 + phase + bit * 12;
        if ((tick + 11) / 5 >= s->received - s->next) return 0;
        // Reject ties instead of guessing a bit.
        const int delta = (int)half_bit(m, tick) - (int)half_bit(m, tick + 6);
        if (!delta) return 0;
        msg[bit / 8] |= (delta > 0) << (7 - bit % 8);
        if (!bit && delta > 0) length = 14;
        if (header && bit == 4 && (msg[0] >> 3) == 1) length = 14;
        if (retry && bit == 4 && (msg[0] >> 3) != 17 && (msg[0] >> 3) != 18) return 0;
        // Reject DF types that valid() can never accept, before slicing the payload.
        if (!header && bit == 4 && !((df_ok >> (msg[0] >> 3)) & 1u)) return 0;
    }
    return length;
}

// Do not reuse partially sliced bytes after a failed phase.
static inline __attribute__((always_inline)) unsigned attempt(modes_t *s, const uint8_t *m, int phase, bool retry, uint8_t *msg,
                               unsigned mask, unsigned *option)
{
    // A retry may only recover an ordinary broadcast.
    unsigned n = slice(s, m, phase, retry, msg, false);
    return n && valid(s, msg, n, mask, option) ? n : 0;
}

// Use the same amplitude scale for clean and repaired Mode S replies.
static uint8_t payload_signal(const uint8_t *m, unsigned phase, unsigned length)
{
    // Measure payload RMS using whole bins inside the data interval.
    const unsigned first = (96 + phase + 4) / 5, end = (96 + phase + length * 96) / 5;
    // The mirrored magnitudes are already centered and bounded by 176.
    unsigned sum = 0;
    // Sum only complete payload bins.
    for (unsigned j = first; j < end; j++) sum += m[j] * m[j];
    // Normalize the estimated amplitude to the CU8 full-scale radius.
    const float amplitude = sqrtf((float)sum / (end - first)) / 128.0f;
    // Saturate before converting to the Beast signal byte.
    return amplitude >= 1 ? 255 : (uint8_t)(255 * amplitude + 0.5f);
}

// Combine the two half_bit weights for each shared bin on the P4.
static inline int margin(const uint8_t *p, int offset)
{
    // Only offset four spans four samples instead of three.
    if (offset == 4) return p[0] - p[3] + 5 * (p[1] - p[2]);
    return (5 - offset) * p[0] + (2 * offset - 3) * p[1] - (2 + offset) * p[2];
}

// Reject ties in the DF or address before initializing the repair workspace.
static inline unsigned protected_field(const uint8_t *m, unsigned tick, unsigned count, unsigned *total)
{
    // Step twelve ticks at a time without dividing inside the loop.
    const uint8_t *p = m + tick / 5;
    // Track the residual ticks within a sample.
    unsigned offset = tick % 5, value = 0;
    while (count--) {
        // Neither a zero DF nor a zero address is eligible for these repairs.
        const int delta = margin(p, offset);
        if (!delta) return 0;
        value = (value << 1) | (delta > 0);
        *total += abs(delta);
        // Two residual ticks sometimes advance the cursor by a third bin.
        const unsigned carry = offset >= 3;
        p += 2 + carry;
        offset = offset + 2 - 5 * carry;
    }
    return value;
}

// Try one payload alignment without changing the ordinary slicer or the address cache.
static unsigned confidence(modes_t *s, const uint8_t *m, int phase, unsigned mask, uint8_t *msg)
{
    // The scan guarantees enough samples for the five-bit DF.
    const unsigned start = 96 + phase;
    // Accumulate confidence over the entire frame, including protected fields.
    unsigned total = 0;
    // Reject other formats before slicing the address.
    const unsigned df = protected_field(m, start, 5, &total);
    // Only a broadcast or all-call can enter the corresponding repair path.
    const bool short_reply = df == 11;
    if (short_reply ? !(mask & MODES_DF11) : (!(mask & MODES_CONFIDENCE) || (df != 17 && df != 18)))
        return 0;
    // Check the last bin once, including partial input at the end of a capture.
    const unsigned bits = short_reply ? 56 : 112;
    if ((start + bits * 12 - 1) / 5 >= s->received - s->next) return 0;
    // Keep the address in a register and avoid ranking bits for unknown aircraft.
    const unsigned address = protected_field(m, start + 8 * 12, 24, &total);
    if (!address || !known(s, address, mask)) return 0;

    // Pack margin and bit index in one register so equal margins favor earlier bits.
    unsigned weak[6];
    memset(weak, 0xff, sizeof weak);
    msg[0] = df << 3;
    msg[1] = address >> 16;
    msg[2] = address >> 8;
    msg[3] = address;
    memset(msg + 4, 0, 10);
    // Record at most one erasure, initially sliced as zero.
    bool tied = false;
    // Rank the three capability bits and the payload, skipping the address.
    for (unsigned bit = 5; bit < bits; bit++) {
        if (bit == 8) bit = 32;
        // Reuse the same overlapping-bin weights as the protected fields.
        const unsigned tick = start + bit * 12;
        // The sign is the hard decision and the magnitude is its confidence.
        const int delta = margin(m + tick / 5, tick % 5);
        msg[bit / 8] |= (delta > 0) << (7 - bit % 8);
        total += abs(delta);
        // Preserve all seven interrogator bits, including on a tie.
        if (short_reply && bit >= 49) {
            if (!delta) return 0;
            continue;
        }
        if (!delta) {
            if (tied) return 0;
            tied = true;
        }
        // Reject most bits with one comparison once the six slots are full.
        const unsigned rank = (abs(delta) << 8) | bit;
        if (rank >= weak[5]) continue;
        // Keep only the weakest six decisions in increasing order.
        unsigned i = 5;
        while (i && rank < weak[i - 1]) {
            weak[i] = weak[i - 1];
            i--;
        }
        weak[i] = rank;
    }

    // A valid slice without an erasure belongs exclusively to ordinary decoding.
    const unsigned syndrome = parity(msg, bits / 8);
    // DF11 overlays an interrogator code on the low parity bits.
    const unsigned limit = short_reply ? 79 : 0;
    // Credit only this path, even when two weak decisions are corrected.
    const unsigned option = short_reply ? MODES_DF11 : MODES_CONFIDENCE;
    if (syndrome <= limit) return tied ? option : 0;

    // A tied bit consumes one decision even when zero was the correct value.
    const bool pairs = !short_reply && (mask & MODES_TWO);
    // Admit margins no larger than half the mean, without division or floating point.
    unsigned count = 0;
    while (count < 6 && (weak[count] >> 8) * (2 * bits) <= total) count++;
    for (unsigned i = 0; i < count; i++) {
        // Right-align short-frame bits in the existing 112-bit syndrome table.
        const unsigned bit = weak[i] & 255;
        // XOR tests a flip without mutating the message or rerunning parity.
        const unsigned remaining = syndrome ^ single[bit + 112 - bits];
        if (remaining <= limit) {
            msg[bit / 8] ^= 128 >> (bit % 8);
            return option;
        }
        if (tied && !pairs) break;
    }
    if (pairs) {
        for (unsigned i = 0; i + 1 < count; i++) {
            // With an erasure only pairs containing the first ranked bit are eligible.
            const unsigned a = weak[i] & 255;
            for (unsigned j = i + 1; j < count; j++) {
                // At most fifteen pairs need a syndrome comparison.
                const unsigned b = weak[j] & 255;
                if ((single[a] ^ single[b]) != syndrome) continue;
                msg[a / 8] ^= 128 >> (a % 8);
                msg[b / 8] ^= 128 >> (b % 8);
                return option;
            }
            if (tied) break;
        }
    }
    return 0;
}

// Preserve the existing header and parity repairs ahead of confidence recovery.
static unsigned primary_repair(modes_t *s, const uint8_t *m, int phase, unsigned mask, uint8_t *msg)
{
    if (slice(s, m, phase, false, msg, mask & MODES_HEADER) != 14) return 0;
    // Require independent evidence for the unmodified address.
    unsigned df = msg[0] >> 3;
    if (!known(s, msg[1] << 16 | msg[2] << 8 | msg[3], mask)) return 0;
    if ((mask & MODES_HEADER) && ((1u << df) & 0x02290002u)) {
        msg[0] = (17 << 3) | (msg[0] & 7);
        return !parity(msg, 14) ? MODES_HEADER : 0;
    }
    if ((mask & MODES_ONE) && (df == 17 || df == 18))
        return repair(msg, parity(msg, 14), mask);
    return 0;
}

// Keep the optional repair search out of the P4's hot candidate code at -O3.
static __attribute__((noinline)) void experiment(modes_t *s, const uint8_t *m, int phase, unsigned mask)
{
    if (s->pending_bit & (MODES_HEADER | MODES_ONE | MODES_TWO)) return;
    // An existing primary repair also takes priority over an adjacent confidence result.
    uint8_t msg[14];
    // Keep repaired bytes private until parity and address checks succeed.
    unsigned option = 0;
    if (mask & (MODES_HEADER | MODES_ONE)) option = primary_repair(s, m, phase, mask, msg);
    if (!option) {
        if (s->pending_bit || !(mask & (MODES_CONFIDENCE | MODES_DF11))) return;
        // Keep the preamble timestamp even when the payload starts a tick early or late.
        static const int8_t offsets[] = {0, -1, 1};
        for (unsigned i = 0; i < 3; i++) {
            // Reject conflicting recoveries across the three alignments.
            uint8_t candidate[14];
            // A zero result means this alignment gave no qualified repair.
            const unsigned result = confidence(s, m, phase + offsets[i], mask, candidate);
            if (!result) continue;
            if (option) {
                if (memcmp(msg, candidate, 14)) return;
            } else {
                option = result;
                memcpy(msg, candidate, 14);
            }
        }
        if (!option) return;
    }
    s->pending_bit = option;
    s->pending_sample = s->next;
    s->pending_phase = phase;
    s->pending_signal = payload_signal(m, phase, option == MODES_DF11 ? 7 : 14);
    memcpy(s->pending, msg, 14);
}

// Keep the detected preamble as the time reference even when payload timing differs.
static inline __attribute__((always_inline)) void candidate_impl(modes_t *s, const uint8_t *m, int floor, modes_emit_t emit, unsigned mask)
{
    // Use the strongest preamble phase for both slicing and timestamps.
    unsigned score = 0;
    // Distinguish the strongest match from its early neighbor.
    int phase = preamble(m, floor, &score, false);
    // Never lower the threshold for a preamble accepted by the stock gate.
    bool weak = phase < 0;
    if (weak && (mask & MODES_WEAK)) {
        phase = preamble(m, floor, &score, true);
    }
    if (phase < 0) return;
    if (phase == 4) {
        // Leave a stronger adjacent peak for the next sample.
        unsigned adjacent = 0;
        // Zero represents a rejected alignment, not a zero noise floor.
        const unsigned neighbor = pulse_floor(m + 1);
        if (neighbor) {
            if (preamble(m + 1, neighbor - 1, &adjacent, weak) >= 0 && adjacent > score) return;
        }
    }
    // Keep only the first parity-validated slice of this preamble.
    uint8_t msg[14];
    // A noisy preamble can put the payload one 12 MHz tick off center.
    unsigned option = 0;
    // Keep stock timing priority before searching more distant offsets.
    unsigned length = attempt(s, m, phase, false, msg, mask, &option);
    if (!length && phase > 0) length = attempt(s, m, phase - 1, true, msg, mask, &option);
    if (!length && phase < 4) length = attempt(s, m, phase + 1, true, msg, mask, &option);
    if (!length && (mask & MODES_RETRY)) {
        for (int p = -3; p <= 7 && !length; p++) {
            if (abs(p - phase) > 1 && ((p >= 0 && p <= 4) || abs(p - phase) == 3))
                length = attempt(s, m, p, true, msg, mask, &option);
        }
        if (length) option = MODES_RETRY;
    }
    if (!length) {
        if (mask & MODES_REPAIRS) experiment(s, m, phase, mask);
        return;
    }
    if (mask & MODES_REPAIRS) s->pending_bit = 0;
    if (weak && option != MODES_AIR) option = MODES_WEAK;
    if (option) credit(s, option, msg, length);
    emit(msg, length, (5 * s->next + phase + 768) & 0xffffffffffffULL, payload_signal(m, phase, length));
    // Adjacent alignments can represent the same physical preamble.
    s->next++;
}

// Compile the default candidate without runtime feature decisions.
static __attribute__((noinline)) void candidate_stock(modes_t *s, const uint8_t *m, int floor, modes_emit_t emit)
{
    candidate_impl(s, m, floor, emit, 0);
}

// Share the option-aware candidate across all enabled scan loops.
static __attribute__((noinline)) void candidate_enabled(modes_t *s, const uint8_t *m, int floor, modes_emit_t emit, unsigned mask)
{
    candidate_impl(s, m, floor, emit, mask);
}

// Allow a clean adjacent alignment to veto the experimental result.
static inline void flush_repair(modes_t *s)
{
    if (!s->pending_bit || s->next <= s->pending_sample + 1) return;
    // Short all-call replies must stay out of the broadcast counters and long Beast frames.
    const unsigned length = s->pending_bit == MODES_DF11 ? 7 : 14;
    credit(s, s->pending_bit, s->pending, length);
    if (s->experimental) {
        // The current scan position can already be in the next input block.
        const uint64_t ticks = (5 * s->pending_sample + s->pending_phase + 768) & 0xffffffffffffULL;
        s->experimental(s->pending, length, ticks, s->pending_signal);
    }
    s->pending_bit = 0;
}

// Scan contiguous candidates using local offsets rather than a 64-bit clock per sample.
static inline __attribute__((always_inline)) void scan(modes_t *s, unsigned minimum, modes_emit_t emit,
                                                       unsigned mask, bool stock, bool legacy_on, bool repair_on)
{
    // The retained tail plus one new batch fits in the mirrored ring.
    const unsigned available = s->received - s->next;
    if (available < minimum) return;
    // Anchor candidate timestamps before skipping noise or duplicates.
    const uint64_t start = s->next;
    // The second copy covers reads that cross the ring boundary.
    const uint8_t *m = s->magnitude + (start & 511);
    // Walk a direct sample pointer and end bound to avoid recomputing m + i each iteration.
    const uint8_t *p = m;
    // Include the final possible complete frame.
    const uint8_t *const end = m + (available - minimum);
#ifdef CONFIG_IDF_TARGET_ESP32P4
    // Force scalar evaluation through the current 8-offset PIE hit window before re-entering SIMD.
    const uint8_t *scan_until = m;
#endif
    while (p <= end) {
        // Zero denotes rejection; a valid floor is encoded one higher.
        if (legacy_on) legacy(s, p, start + (size_t)(p - m));
#ifdef CONFIG_IDF_TARGET_ESP32P4
        // Skip empty 8-offset noise windows in PIE when Mode A/C is disabled.
        if (!legacy_on && p >= scan_until && ((uintptr_t)p & 15u) == 0u && p + 15 <= end) {
            p = modes_scan_pie(p, end);
            scan_until = p + 8;
            if (p > end) break;
        }
#endif
        // Evaluate Mode S independently of any legacy candidate.
        const unsigned level = pulse_floor(p);
        if (level) {
            s->next = start + (size_t)(p - m);
            if (repair_on) flush_repair(s);
            if (stock) candidate_stock(s, p, level - 1, emit);
            else candidate_enabled(s, p, level - 1, emit, mask);
            p = m + (s->next - start);
        }
        p++;
    }
    s->next = start + (size_t)(p - m);
    if (repair_on) flush_repair(s);
}

// Convert batches of CU8 pairs and retain up to 288 bins for a partial frame.
static inline __attribute__((always_inline)) void feed(modes_t *s, const uint8_t *iq, size_t pairs,
                                                       modes_emit_t emit, unsigned mask, unsigned limit,
                                                       bool stock, bool legacy_on, bool repair_on)
{
    if (!pairs) scan(s, 154, emit, mask, stock, legacy_on, repair_on);
    while (pairs) {
        // Never overwrite an untested preamble or wrap the output pointer.
        unsigned room = 512 - (s->received & 511);
        if (room > limit) room = limit;
        if (room > pairs) room = pairs;
        // Mirror magnitudes for a contiguous scan across ring wrap.
        uint8_t *out = s->magnitude + (s->received & 511);
        convert_magnitudes(iq, out, room);
        iq += room << 1;
        s->received += room;
        pairs -= room;
        scan(s, 513 - limit, emit, mask, stock, legacy_on, repair_on);
    }
}

// Specialize the default loop once per input block.
void modes_feed(modes_t *s, const uint8_t *iq, size_t pairs, modes_emit_t emit)
{
    // Read the block selection once, including on drain.
    const unsigned mask = s->mask;
    if (!mask) {
        feed(s, iq, pairs, emit, 0, 224, true, false, false);
        return;
    }
    // Positive three-tick offsets can require one additional bin.
    const unsigned limit = mask & MODES_RETRY ? 223 : 224;
    // Only these two predicates change work inside the scan loop.
    const bool repair_on = mask & MODES_REPAIRS;
    if (mask & MODES_AC) {
        if (repair_on) feed(s, iq, pairs, emit, mask, limit, false, true, true);
        else feed(s, iq, pairs, emit, mask, limit, false, true, false);
    } else {
        if (repair_on) feed(s, iq, pairs, emit, mask, limit, false, false, true);
        else feed(s, iq, pairs, emit, mask, limit, false, false, false);
    }
}
