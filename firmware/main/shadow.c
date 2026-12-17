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

void shadow_reset(bool restart)
{
    memset(&meter, 0, sizeof(meter));
    policy.quiet = 0;
    if (restart) policy.startup = 4;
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
    minute.positions += pending.positions;
    minute.clipping += observation.counts.clipped >= 1201;
    minute.pressure += observation.reason >= GAIN_NOISY;
    minute.severe += observation.reason == GAIN_SEVERE;
    minute.quiet += !observation.counts.loud && observation.counts.below_high > 214 && observation.counts.low >= 1072;
    if ((observation.intervals + 1) % RECEPTION_INTERVALS == 0) {
        observation.minute = minute;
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
