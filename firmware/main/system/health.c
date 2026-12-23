#include "health.h"

// Start with no evidence until each owner publishes progress.
progress_bus_t progress_bus;

// Distinguish a healthy idle receiver from an active receiver or a stalled service.
const char *health_condition(const health_state_t *state)
{
    if (state->fatal || state->suspended) return "recovering";
    if (state->ready) return state->radio == ABSENT ? "waiting" : "running";
    if (!state->initialized || (state->radio == INSTALLING && !state->seen[OWNER_TICK])) return "starting";
    return "degraded";
}

// Saturate at the recovery threshold rather than wrapping.
unsigned health_streak(unsigned previous, bool failure, bool trial)
{
    return trial || !failure ? 0 : previous >= 2 ? 3 : previous + 1;
}

// Prioritize expired deadlines over temporary startup conditions.
static void problem(health_state_t *s, service_t cause, bool expired)
{
    if (!s->reason || (expired && !s->fatal)) s->reason = cause;
    s->fatal |= expired;
    s->ready = false;
}

// Advance independent deadlines even when a different service is unavailable.
void health_step(health_state_t *s, const health_input_t *in)
{
    // Unsigned differences tolerate the millisecond counter wrapping.
    const uint32_t now = in->now;
    if (!s->initialized) s->started = now;
    // Track each real event separately from grace period resets.
    for (unsigned i = 0; i < EVENTS; ++i) {
        if (!s->initialized || in->events[i] != s->last[i]) s->since[i] = now;
        if (in->events[i] != s->last[i]) {
            s->seen[i] = true;
            s->observed[i] = now;
            s->last[i] = in->events[i];
        }
    }
    s->initialized = true;
    s->reason = OK_SERVICE;
    s->radio = in->radio;
    s->fatal = false;
    s->ready = !in->recovery && !in->updating && !in->paused;
    if (in->updating || s->updating) s->since[HTTP_TICK] = now;
    s->updating = in->updating;
    if (!s->seen[NETWORK_TICK] || now - s->since[NETWORK_TICK] >= 30000)
        problem(s, NETWORK, now - s->since[NETWORK_TICK] >= 30000);
    if (!in->updating && (!s->seen[HTTP_TICK] || now - s->since[HTTP_TICK] >= 30000))
        problem(s, HTTP_SERVICE, now - s->since[HTTP_TICK] >= 30000);
    if (in->recovery) return;
    // Missing workers receive the full startup window before escalation.
    const bool late = now - s->started >= 30000;
    if (!in->sender) problem(s, SENDER, late);
    else if (!s->seen[SENDER_TICK] || now - s->since[SENDER_TICK] >= 10000)
        problem(s, SENDER, now - s->since[SENDER_TICK] >= 10000);
    if (s->suspended || in->paused) {
        s->since[OWNER_TICK] = s->since[SAMPLE] = s->since[RETURNED] = now;
        s->attached = s->pending = false;
    }
    s->suspended = in->paused;
    if (in->paused) return;
    if (in->radio == SAFE_MODE) {
        problem(s, USB_DISABLED, false);
        return;
    }
    if (!in->decoder) problem(s, DECODER, late);
    if (in->radio == INSTALLING) problem(s, ACQUISITION, late);
    if (!s->seen[OWNER_TICK] || now - s->since[OWNER_TICK] >= 30000)
        problem(s, ACQUISITION, now - s->since[OWNER_TICK] >= 30000);
    if (!s->pending || !in->pending) s->since[RETURNED] = now;
    s->pending = in->pending;
    if (in->pending && now - s->since[RETURNED] >= 5000) problem(s, DECODER, true);
    if (in->radio == FOREIGN_RADIO) problem(s, UNSUPPORTED, false);
    if (!s->attached) s->since[SAMPLE] = now;
    s->attached = in->radio == ATTACHED;
    if (s->attached) {
        if (!in->current_decode || now - s->since[SAMPLE] >= 1000)
            problem(s, ACQUISITION, now - s->since[SAMPLE] >= 30000);
        if (!s->seen[DECODED] || now - s->since[DECODED] >= 1000)
            problem(s, DECODER, now - s->since[DECODED] >= 30000 && in->current_decode);
    }
}
