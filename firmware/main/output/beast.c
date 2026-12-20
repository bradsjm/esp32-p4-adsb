#include "beast.h"

// Escape only the body; the leading marker occurs exactly once.
size_t beast_encode(uint8_t out[BEAST_MAX], const uint8_t *msg, size_t length,
                    uint64_t ticks, uint8_t signal)
{
    if (length != 2 && length != 7 && length != 14) return 0;
    out[0] = 0x1a;
    out[1] = length == 2 ? 0x31 : length == 7 ? 0x32 : 0x33;
    // Track the next available byte in the caller's buffer.
    size_t used = 2;
    // Emit the low 48 timestamp bits in network order before signal and payload.
    for (size_t i = 0; i < 7 + length; i++) {
        // Extract one unescaped byte from its original field.
        const uint8_t byte = i < 6 ? ticks >> (40 - 8*i) : i == 6 ? signal : msg[i-7];
        out[used++] = byte;
        if (byte == 0x1a) out[used++] = byte;
    }
    return used;
}
