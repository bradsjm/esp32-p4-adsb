#include "decoder_options.h"
#include "settings.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"

// Tag each slot so an idle minute never inherits old measurements.
typedef struct {
    // Lazily invalidate prior configurations instead of clearing a ring under lock.
    uint32_t generation, minute;
    // Use the session representation for rolling sums too.
    decoder_window_t totals;
} bucket_t;

// The worker takes this lock inside the epoch fence. Readers never take the fence.
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
// Keep the last hour in RAM only.
static bucket_t buckets[60];
// Keep all published counts until a changed mask actually takes effect.
static decoder_window_t session;
// Separate the request from the last successful publication.
static modes_options_t requested, active;
// Distinguish an uninitialized session and stale buckets.
static uint32_t generation;
// Measure coverage independently of traffic.
static int64_t started;
// Retry a snapshot only if the worker rotates buckets while reading.
static uint32_t last_minute;

// Cache only the last verified startup mask.
static int saved = -1;

// Distinguish a missing key from malformed or unreadable settings.
static int read_saved(void)
{
    // Open a fresh handle for independent readback.
    nvs_handle_t handle;
    // No namespace is the first-boot default.
    esp_err_t err = nvs_open(SETTINGS_NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) return MODES_DEFAULT;
    if (err) return -1;
    // Read the old byte only until the first successful save in the wider format.
    modes_options_t value = 0;
    err = nvs_get_u16(handle, "decoder_v2", &value);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        // Preserve the original key for firmware rollback.
        uint8_t legacy = 0;
        err = nvs_get_u8(handle, "decoder_v1", &legacy);
        value = legacy;
    }
    nvs_close(handle);
    // A missing key uses the readsb-matching factory default.
    if (err == ESP_ERR_NVS_NOT_FOUND) return MODES_DEFAULT;
    // Preserve older selections without opting anyone into weak-bit repair.
    if ((value & MODES_ONE) && !(value & MODES_CONFIDENCE)) value &= ~MODES_TWO;
    return !err && modes_allowed(value) ? value : -1;
}

void decoder_options_load(void)
{
    // Never hold the publication lock across flash I/O.
    int value = read_saved();
    portENTER_CRITICAL(&lock);
    saved = value;
    requested = value < 0 ? 0 : value;
    portEXIT_CRITICAL(&lock);
}

bool decoder_options_save(modes_options_t mask)
{
    if (!modes_allowed(mask)) return false;
    // Keep the startup mask independent of Wi-Fi, gain and Beast settings.
    nvs_handle_t handle;
    // Verify the effective value even if the commit reports an error.
    esp_err_t err = nvs_open(SETTINGS_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (!err) {
        err = nvs_set_u16(handle, "decoder_v2", mask);
        if (!err) err = nvs_commit(handle);
        nvs_close(handle);
    }
    // Publish the observed value rather than the proposed mask.
    int value = read_saved();
    portENTER_CRITICAL(&lock);
    saved = value;
    portEXIT_CRITICAL(&lock);
    return !err && value == mask;
}

bool decoder_options_apply(unsigned mask)
{
    if (!modes_allowed(mask)) return false;
    portENTER_CRITICAL(&lock);
    requested = mask;
    portEXIT_CRITICAL(&lock);
    return true;
}

modes_options_t decoder_options_requested(void)
{
    portENTER_CRITICAL(&lock);
    // Read the request without exposing the worker state.
    modes_options_t mask = requested;
    portEXIT_CRITICAL(&lock);
    return mask;
}

void decoder_options_commit_block(const modes_t *state, unsigned broadcasts, int64_t now_us)
{
    // Use monotonic minutes, including periods without samples.
    uint32_t minute = now_us / 60000000;
    portENTER_CRITICAL(&lock);
    if (!generation || active != state->mask) {
        generation++;
        active = state->mask;
        started = now_us;
        session = (decoder_window_t){0};
    }
    last_minute = minute;
    // Only one slot can receive counts during this minute.
    bucket_t *slot = &buckets[minute % 60];
    if (slot->minute != minute || slot->generation != generation)
        *slot = (bucket_t){.generation = generation, .minute = minute};
    // Remove only new clean broadcasts from the external callback count.
    unsigned extra = 0, experimental = 0;
    for (unsigned i = 0; i < MODES_OPTION_COUNT; i++) {
        // Skip any inactive or unsuccessful recovery paths.
        unsigned count = state->credits.counts[i];
        if (!count) continue;
        // A credit can also represent a non-broadcast reply.
        unsigned es = state->credits.es_counts[i];
        if (i < 4) extra += es;
        else experimental += es;
        slot->totals.counts[i] += count;
        session.counts[i] += count;
        slot->totals.es_counts[i] += es;
        session.es_counts[i] += es;
    }
    slot->totals.stock_es += broadcasts - extra;
    session.stock_es += broadcasts - extra;
    slot->totals.extra_es += extra;
    session.extra_es += extra;
    slot->totals.experimental_es += experimental;
    session.experimental_es += experimental;
    portEXIT_CRITICAL(&lock);
}

// Fold a stable copy after releasing the lock for the next transfer.
static void add(decoder_window_t *sum, const decoder_window_t *part)
{
    sum->stock_es += part->stock_es;
    sum->extra_es += part->extra_es;
    sum->experimental_es += part->experimental_es;
    for (unsigned i = 0; i < MODES_OPTION_COUNT; i++) {
        sum->counts[i] += part->counts[i];
        sum->es_counts[i] += part->es_counts[i];
    }
}

void decoder_options_snapshot(decoder_options_t *out, int64_t now_us)
{
    for (;;) {
        portENTER_CRITICAL(&lock);
        // Read the one mutable slot together with the corresponding session.
        uint32_t anchor = last_minute;
        // A worker may have published between clock sampling and lock acquisition.
        uint32_t now = now_us / 60000000;
        if (now < anchor) now = anchor;
        // Copy one bucket at a time so the worker need not wait for the sum.
        bucket_t part = buckets[anchor % 60];
        *out = (decoder_options_t){.requested = requested, .active = active, .saved = saved, .generation = generation,
            .session = session, .elapsed_s = generation && now_us > started ? (now_us - started) / 1000000 : 0};
        portEXIT_CRITICAL(&lock);
        if (!out->generation) return;
        for (unsigned age = 0; age < 60 && age <= now; age++) {
            // Exclude future slots after idle periods and avoid rereading the mutable slot.
            uint32_t minute = now - age;
            if (minute > anchor) continue;
            if (minute != anchor) {
                portENTER_CRITICAL(&lock);
                part = buckets[minute % 60];
                portEXIT_CRITICAL(&lock);
            }
            if (part.generation != out->generation || part.minute != minute) continue;
            if (age < 15) add(&out->m15, &part.totals);
            add(&out->h1, &part.totals);
        }
        portENTER_CRITICAL(&lock);
        // A rotation can replace a previously immutable slot during traversal.
        bool stable = generation == out->generation && last_minute == anchor;
        portEXIT_CRITICAL(&lock);
        if (stable) return;
    }
}
