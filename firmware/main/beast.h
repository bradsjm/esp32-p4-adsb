#pragma once
#include <stddef.h>
#include <stdint.h>

// Reserve the marker, type and up to 21 doubled body bytes.
#define BEAST_MAX 44

// Encode a validated Mode S message without changing its parity or clock.
size_t beast_encode(uint8_t out[BEAST_MAX], const uint8_t *msg, size_t length,
                    uint64_t ticks, uint8_t signal);
