// Decode Mode S at 2.4 million CU8 pairs per second without bit correction.
#include "modes.h"
#include <stdbool.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

// Invalidate overlap, timestamps and address-parity evidence together.
void modes_reset(modes_t *s)
{
    memset(s, 0, sizeof(*s));
}

// Verify the full message, including its transmitted parity bits.
static bool valid(modes_t *s, const uint8_t *msg, unsigned length)
{
    // Divide by the Mode S generator, retaining the 24-bit syndrome.
    uint32_t syndrome = 0;
    // Process most significant bit first.
    for (unsigned j = 0; j < length - 3; j++) {
        syndrome ^= (uint32_t)msg[j] << 16;
        // Shift a byte through the polynomial.
        for (unsigned b = 0; b < 8; b++)
            syndrome = ((syndrome << 1) ^ ((syndrome & 0x800000) ? 0xfff409 : 0)) & 0xffffff;
    }
    syndrome ^= (msg[length-3] << 16) | (msg[length-2] << 8) | msg[length-1];
    // Decode the downlink format independently of the capability bits.
    const unsigned df = msg[0] >> 3;
    // Only independently validated ICAO broadcasts can seed address parity.
    const uint32_t address = (msg[1] << 16) | (msg[2] << 8) | msg[3];
    if (df == 4 || df == 5 || df == 20 || df == 21) {
        // A collision evicts an old key rather than accepting a partial match.
        const unsigned slot = syndrome & 255;
        return syndrome && s->address[slot] == syndrome && s->expires[slot] > s->next;
    }
    if (df == 11) {
        if (syndrome > 79) return false;
    } else if (syndrome || (df != 17 && df != 18)) return false;
    if (!syndrome && address && address != 0xffffff && (df != 18 || !(msg[0] & 7))) {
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
static int preamble(const uint8_t *m, int floor, unsigned *strength)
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
    unsigned best = power * 3 / 4;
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
static unsigned slice(modes_t *s, const uint8_t *m, int phase, bool retry, uint8_t msg[14])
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
        if (retry && bit == 4 && (msg[0] >> 3) != 17 && (msg[0] >> 3) != 18) return 0;
    }
    return valid(s, msg, length) ? length : 0;
}

// Keep the detected preamble as the time reference even when payload timing differs.
static void candidate(modes_t *s, const uint8_t *m, int floor, modes_emit_t emit)
{
    // Use the strongest preamble phase for both slicing and timestamps.
    unsigned score = 0;
    // Distinguish the strongest match from its early neighbor.
    const int phase = preamble(m, floor, &score);
    if (phase < 0) return;
    if (phase == 4) {
        // Leave a stronger adjacent peak for the next sample.
        unsigned adjacent = 0;
        // Zero represents a rejected alignment, not a zero noise floor.
        const unsigned neighbor = pulse_floor(m + 1);
        if (neighbor && preamble(m + 1, neighbor - 1, &adjacent) >= 0 && adjacent > score) return;
    }
    // Keep only the first parity-validated slice of this preamble.
    uint8_t msg[14];
    // A noisy preamble can put the payload one 12 MHz tick off center.
    unsigned length = slice(s, m, phase, false, msg);
    if (!length && phase > 0) length = slice(s, m, phase - 1, true, msg);
    if (!length && phase < 4) length = slice(s, m, phase + 1, true, msg);
    if (!length) return;
    // Measure payload RMS using whole bins inside the data interval.
    const unsigned first = (96 + phase + 4) / 5, end = (96 + phase + length * 96) / 5;
    // The mirrored magnitudes are already centered and bounded by 176.
    unsigned sum = 0;
    // Only validated messages pay for the signal estimate.
    for (unsigned j = first; j < end; j++) sum += m[j] * m[j];
    // Normalize the estimated amplitude to the CU8 full-scale radius.
    const float amplitude = sqrtf((float)sum / (end - first)) / 128.0f;
    // Saturate before converting to the Beast signal byte.
    const uint8_t signal = amplitude >= 1 ? 255 : (uint8_t)(255 * amplitude + 0.5f);
    emit(msg, length, (5 * s->next + phase + 768) & 0xffffffffffffULL, signal);
    // Adjacent alignments can represent the same physical preamble.
    s->next++;
}

// Scan contiguous candidates using local offsets rather than a 64-bit clock per sample.
static void scan(modes_t *s, unsigned minimum, modes_emit_t emit)
{
    // The retained tail plus one new batch fits in the mirrored ring.
    const unsigned available = s->received - s->next;
    if (available < minimum) return;
    // Anchor candidate timestamps before skipping noise or duplicates.
    const uint64_t start = s->next;
    // The second copy covers reads that cross the ring boundary.
    const uint8_t *m = s->magnitude + (start & 511);
    // Include the final possible complete frame.
    unsigned i = 0;
    while (i <= available - minimum) {
        // Zero denotes rejection; a valid floor is encoded one higher.
        const unsigned level = pulse_floor(m + i);
        if (level) {
            s->next = start + i;
            candidate(s, m + i, level - 1, emit);
            i = s->next - start;
        }
        i++;
    }
    s->next = start + i;
}

// Convert batches of CU8 pairs and retain up to 288 bins for a partial frame.
void modes_feed(modes_t *s, const uint8_t *iq, size_t pairs, modes_emit_t emit)
{
    if (!pairs) scan(s, 154, emit);
    while (pairs) {
        // Never overwrite an untested preamble or wrap the output pointer.
        unsigned room = 512 - (s->received & 511);
        if (room > 224) room = 224;
        if (room > pairs) room = pairs;
        // Mirror magnitudes for a contiguous scan across ring wrap.
        uint8_t *out = s->magnitude + (s->received & 511);
        // Approximate magnitude by max plus three eighths of min.
        #pragma GCC unroll 4
        for (unsigned j = 0; j < room; j++, iq += 2) {
            // Center both unsigned components before rectification.
            const int x = abs(iq[0] - 128), y = abs(iq[1] - 128);
            // Select the larger component without changing the integer rounding.
            const int high = x > y ? x : y, low = x > y ? y : x;
            out[j] = out[j + 512] = high + (3 * low >> 3);
        }
        s->received += room;
        pairs -= room;
        scan(s, 289, emit);
    }
}
