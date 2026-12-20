#include "adaptive.h"

void adaptive_cancel(adaptive_t *a)
{
    a->quiet = 0;
    if (a->target == a->stable) return;
    a->target = a->stable;
    a->reversions++;
    a->confirming = false;
    a->cooldown = 30;
}

void adaptive_step(adaptive_t *a, reception_t sample, int lower, int higher)
{
    if (a->target != a->stable) {
        // Charge the measured interruption to the first candidate minute.
        const uint64_t elapsed = 60000ULL + (a->confirming ? 0 : a->last_pause_ms);
        // Protect diversity and low-margin reception even when nearby aircraft raise volume.
        if (sample.overflow ||
            (a->baseline.aircraft >= 10 && sample.aircraft * 10 < a->baseline.aircraft * 9) ||
            (a->baseline.low_margin >= 20 && sample.low_margin * 6000000ULL < 90 * elapsed * a->baseline.low_margin) ||
            (a->target > a->stable && sample.clipping >= 60) ||
            sample.frames * 6000000ULL < 105 * elapsed * a->baseline.frames ||
            (a->baseline.positions >= 20 && sample.positions * 6000000ULL < 90 * elapsed * a->baseline.positions)) {
            adaptive_cancel(a);
        } else if (!a->confirming) {
            a->confirming = true;
        } else {
            a->stable = a->target;
            a->confirming = false;
            a->cooldown = 5;
        }
        return;
    }
    if (a->cooldown) {
        a->cooldown--;
        return;
    }
    if (sample.overflow || sample.frames < 100) {
        a->quiet = 0;
        return;
    }
    // Avoid sacrificing reception for a single nearby transmission.
    const bool pressure = sample.pressure >= 90 || sample.severe >= 12 || sample.clipping >= 60;
    // Require two minutes of low noise without severe overload before raising gain.
    const bool quiet = sample.quiet >= 114 && !sample.clipping && !sample.severe && sample.pressure <= 6;
    a->quiet = quiet ? a->quiet + 1 : 0;
    // Compare adjacent supported steps only. Larger increases need more quiet minutes.
    const unsigned quiet_minutes = higher - a->stable > 30 ? 4 : 2;
    if (pressure && lower > 0 && lower < a->stable) a->target = lower;
    else if (a->quiet >= quiet_minutes && higher > a->stable) a->target = higher;
    if (a->target == a->stable) return;
    a->quiet = 0;
    a->baseline = sample;
    a->trials++;
}

const char *adaptive_phase(const adaptive_t *a)
{
    if (a->cooldown) return "Cooldown";
    if (a->confirming) return "Confirming";
    return a->stable == a->target ? "Monitoring" : "Testing";
}
