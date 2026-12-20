#include "shadow.h"
#include <string.h>

// Only the decoder worker touches this measurement state.
static gain_meter_t meter;
// Accumulate frames until the next completed observation.
static traffic_t pending;
// Retain approximately ten seconds of complete blocks.
static traffic_t history[20];
// Preserve decision counts across rolling window expiration.
static shadow_t observation;
// Keep gain-specific low-margin counts separate from traffic.
static unsigned low_margin;
// Keep the last complete traffic snapshot and the current minute on the worker.
static reception_t traffic, minute;
// Match the rolling duration without depending on the gain meter's reset schedule.
enum { RATE_BUCKETS = 20, BLOCKS_PER_BUCKET = GAIN_SAMPLES / GAIN_PAIRS };
// Count frames in each fixed-duration bucket independently of gain changes.
static struct {
    // Track accepted messages and DF17 airborne position reports.
    unsigned messages, positions;
} rates[RATE_BUCKETS];
// Advance both windows in accepted blocks, excluding settling samples.
static unsigned blocks, slot, intervals;
// Bin DF17 amplitudes until the matching half-second noise estimate is known.
static unsigned amplitudes[256];
// Mark the second sighting in bit 24, outside the 24-bit aircraft address.
static uint32_t addresses[128];
// Reuse only the populated prefix within each minute.
static unsigned used;

void shadow_reset(bool reset_traffic)
{
    memset(&meter, 0, sizeof(meter));
    memset(amplitudes, 0, sizeof(amplitudes));
    if (reset_traffic) {
        used = blocks = slot = intervals = 0;
        traffic = minute = (reception_t){0};
        memset(rates, 0, sizeof(rates));
    }
    low_margin = 0;
    pending = (traffic_t){0};
    memset(history, 0, sizeof(history));
    observation = (shadow_t){0};
}

void shadow_frame(const uint8_t *msg, uint8_t signal, unsigned length, uint64_t offset)
{
    // The decoder can accept a preamble in the retained tail of the preceding block.
    gain_skip(&meter, offset, (uint8_t)(16 * length));
    rates[slot].messages++;
    if (signal <= 14) pending.weak++;
    else if (signal >= 181) pending.strong++;
    else pending.medium++;
    if (msg[0] >> 3 != 17) return;
    amplitudes[signal]++;
    // Exclude reserved addresses from aircraft diversity.
    const uint32_t id = (msg[1] << 16) | (msg[2] << 8) | msg[3];
    if (id && id != 0xffffff && !minute.overflow) {
        // Search the bounded set on validated DF17 frames only.
        unsigned i = 0;
        while (i < used && (addresses[i] & 0xffffff) != id) i++;
        if (i == used) {
            if (used == sizeof(addresses) / sizeof(addresses[0])) minute.overflow = true;
            else addresses[used++] = id;
        } else if (addresses[i] == id) {
            addresses[i] |= 1u << 24;
            minute.aircraft++;
        }
    }
    // Exclude velocity, surface, identity and status reports.
    const unsigned code = msg[4] >> 3;
    if ((code >= 9 && code <= 18) || (code >= 20 && code <= 22)) {
        pending.positions++;
        rates[slot].positions++;
    }
}

// Publish one rolling snapshot for each half-second of decoded input.
bool reception_block(reception_t *out)
{
    if (++blocks < BLOCKS_PER_BUCKET) return false;
    blocks = 0;
    if (++intervals == RECEPTION_INTERVALS) {
        traffic.aircraft = minute.aircraft;
        traffic.overflow = minute.overflow;
        traffic.complete = true;
        intervals = used = 0;
        minute = (reception_t){0};
    }
    traffic.messages += rates[slot].messages;
    traffic.positions += rates[slot].positions;
    if (traffic.blocks < RATE_BUCKETS * BLOCKS_PER_BUCKET) traffic.blocks += BLOCKS_PER_BUCKET;
    *out = traffic;
    slot = (slot + 1) % RATE_BUCKETS;
    traffic.messages -= rates[slot].messages;
    traffic.positions -= rates[slot].positions;
    rates[slot].messages = rates[slot].positions = 0;
    return true;
}

bool shadow_block(const uint8_t *iq, shadow_t *out)
{
    pending.blocks++;
    if (!gain_measure(&meter, iq, &observation.counts)) return false;
    observation.clipped_total += observation.counts.clipped;
    observation.positions_total += pending.positions;
    // Compare amplitude scales exactly: 65535 / 255 = 257. Six times the median is +15.6 dB.
    for (unsigned i = 0; i < 256; i++) {
        if (257 * i <= 6u * observation.counts.median) low_margin += amplitudes[i];
        amplitudes[i] = 0;
    }
    if ((observation.intervals + 1) % RECEPTION_INTERVALS == 0) {
        observation.low_margin_minute = low_margin;
        low_margin = 0;
    }
    history[observation.intervals++ % 20] = pending;
    pending = (traffic_t){0};
    observation.traffic = (traffic_t){0};
    for (unsigned i = 0; i < 20; i++) {
        observation.traffic.weak += history[i].weak;
        observation.traffic.medium += history[i].medium;
        observation.traffic.strong += history[i].strong;
        observation.traffic.positions += history[i].positions;
        observation.traffic.blocks += history[i].blocks;
    }
    *out = observation;
    return true;
}
