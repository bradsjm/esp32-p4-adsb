#include "shadow.h"
#include <string.h>

// Only the decoder worker touches this measurement state.
static gain_meter_t meter;
// Never credit an unapplied reduction or simulate a different gain.
static gain_policy_t policy = {.startup = 4};
// Accumulate frames until the next completed observation.
static traffic_t pending;
// Retain approximately ten seconds of complete blocks.
static traffic_t history[20];
// Preserve decision counts across rolling window expiration.
static shadow_t observation;
// Keep the partial minute private to the worker.
static reception_t minute;
// Bin DF17 amplitudes until the matching half-second noise estimate is known.
static unsigned amplitudes[256];
// Mark the second sighting in bit 24, outside the 24-bit aircraft address.
static uint32_t addresses[128];
// Reuse only the populated prefix within each minute.
static unsigned used;

void shadow_reset(bool restart)
{
    memset(&meter, 0, sizeof(meter));
    policy.quiet = 0;
    if (restart) policy.startup = 4;
    memset(amplitudes, 0, sizeof(amplitudes));
    used = 0;
    pending = (traffic_t){0};
    minute = (reception_t){0};
    memset(history, 0, sizeof(history));
    observation = (shadow_t){0};
}

void shadow_frame(const uint8_t *msg, uint8_t signal)
{
    if (signal <= 14) pending.weak++;
    else if (signal >= 181) pending.strong++;
    else pending.medium++;
    if (msg[0] >> 3 == 17 || msg[0] >> 3 == 18) minute.frames++;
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
    if ((code >= 9 && code <= 18) || (code >= 20 && code <= 22)) pending.positions++;
}

bool shadow_block(const uint8_t *iq, shadow_t *out)
{
    pending.blocks++;
    if (!gain_measure(&meter, iq, &observation.counts)) return false;
    observation.clipped_total += observation.counts.clipped;
    observation.positions_total += pending.positions;
    observation.reason = gain_decide(&policy, observation.counts);
    // Require severe signals and at least 1% clipped pairs in each interval.
    observation.overload = observation.reason == GAIN_SEVERE && observation.counts.clipped >= 12001
        ? observation.overload + 1 : 0;
    // Compare amplitude scales exactly: 65535 / 255 = 257. Six times the median is +15.6 dB.
    for (unsigned i = 0; i < 256; i++) {
        if (257 * i <= 6u * observation.counts.median) minute.low_margin += amplitudes[i];
        amplitudes[i] = 0;
    }
    minute.positions += pending.positions;
    minute.clipping += observation.counts.clipped >= 1201;
    minute.pressure += observation.reason >= GAIN_NOISY;
    minute.severe += observation.reason == GAIN_SEVERE;
    minute.quiet += !observation.counts.loud && observation.counts.below_high > 214 && observation.counts.low >= 1072;
    if ((observation.intervals + 1) % RECEPTION_INTERVALS == 0) {
        observation.minute = minute;
        used = 0;
        minute = (reception_t){0};
    }
    observation.up += observation.reason == GAIN_QUIET;
    observation.down += observation.reason >= GAIN_NOISY;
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
