#pragma once
#include <stddef.h>
#include <stdint.h>

// Pass wire bytes synchronously with the Mode S bit-56 or Mode A/C F1 timestamp.
typedef void (*modes_emit_t)(const uint8_t *bytes, size_t length, uint64_t ticks, uint8_t signal);

// Persist these bits in the same order as the per-option counts.
typedef uint16_t modes_options_t;
// Bits four and above select experimental replies.
enum {
    MODES_CACHE = 1, MODES_RETRY = 2, MODES_AIR = 4, MODES_WEAK = 8,
    MODES_ONE = 16, MODES_HEADER = 32, MODES_TWO = 64, MODES_AC = 128,
    // Retry uncertain ADS-B broadcasts and all-call replies independently.
    MODES_CONFIDENCE = 256, MODES_DF11 = 512,
    // Index all counter vectors by the option's bit position.
    MODES_OPTION_COUNT = 10,
    // These paths defer delivery until a clean adjacent alignment has been ruled out.
    MODES_REPAIRS = MODES_ONE | MODES_HEADER | MODES_CONFIDENCE | MODES_DF11
};

// Follow readsb defaults: known-aircraft memory, multi-phase demodulation, air-to-air replies, single-bit correction
// and DF-type correction are enabled there without flags. Weak starts, two-bit correction and Mode A/C stay opt-in.
enum { MODES_DEFAULT = MODES_CACHE | MODES_RETRY | MODES_AIR | MODES_ONE | MODES_HEADER };

// Reject unsupported masks before narrowing the JSON number.
static inline int modes_allowed(unsigned mask)
{
    // Both repair stages must be selected before trying a weak pair.
    const unsigned required = MODES_ONE | MODES_CONFIDENCE;
    return mask < (1u << MODES_OPTION_COUNT) && (!(mask & MODES_TWO) || (mask & required) == required);
}

// Accumulate credits between worker publications.
typedef struct {
    // Count one successful path per preamble and identify its broadcast subset.
    uint32_t counts[MODES_OPTION_COUNT], es_counts[MODES_OPTION_COUNT];
} modes_counts_t;

// Initialize the immutable repair lookup before starting the worker.
void modes_prepare(void);

// Keep the sample window and recent confirmed addresses local to one receiver.
typedef struct {
    // Mirror the circular buffer so a candidate never needs a split read; align for 128-bit PIE stores.
    uint8_t magnitude[1024] __attribute__((aligned(16)));
    // Locate the next arrival and untested preamble in complex samples.
    uint64_t received, next;
    // Cache address-parity keys for one minute of continuous input.
    uint32_t address[256];
    // Expire each direct-mapped slot by sample time.
    uint64_t expires[256];
    // Keep direct evidence intact when the supplementary table evicts a key.
    uint32_t keys[256];
    // Expire supplementary evidence on the same sample clock.
    uint64_t until[256];
    // Select one configuration for the entire input block.
    modes_options_t mask;
    // Publish credits only after validating the acquisition epoch.
    modes_counts_t credits;
    // Delay repair credit until the adjacent clean alignment has been checked.
    uint64_t pending_sample;
    // Keep the repair marker next to its sample for the frequent flush check.
    modes_options_t pending_bit;
    // Preserve the original alignment and signal through the clean-neighbor check.
    uint8_t pending[14], pending_phase, pending_signal;
    // Keep optional forwarding independent of ordinary reception and gain metrics.
    modes_emit_t experimental;
} modes_t;

// Start a new capture epoch without carrying partial frames across gaps.
void modes_reset(modes_t *state);
// Supply complete CU8 pairs; pass zero pairs to drain the final window at EOF.
void modes_feed(modes_t *state, const uint8_t *iq, size_t pairs, modes_emit_t emit);
