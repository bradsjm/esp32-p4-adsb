#pragma once
#include <stddef.h>
#include <stdint.h>

// Pass validated wire bytes and the end-of-bit-56 timestamp synchronously.
typedef void (*modes_emit_t)(const uint8_t *bytes, size_t length, uint64_t ticks, uint8_t signal);

// Keep the sample window and recent confirmed addresses local to one receiver.
typedef struct {
    // Mirror the circular buffer so a candidate never needs a split read.
    uint8_t magnitude[1024];
    // Locate the next arrival and untested preamble in complex samples.
    uint64_t received, next;
    // Cache address-parity keys for one minute of continuous input.
    uint32_t address[256];
    // Expire each direct-mapped slot by sample time.
    uint64_t expires[256];
} modes_t;

// Start a new capture epoch without carrying partial frames across gaps.
void modes_reset(modes_t *state);
// Supply complete CU8 pairs; pass zero pairs to drain the final window at EOF.
void modes_feed(modes_t *state, const uint8_t *iq, size_t pairs, modes_emit_t emit);
