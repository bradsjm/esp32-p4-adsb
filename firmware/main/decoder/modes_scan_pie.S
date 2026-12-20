// Fast-forward Mode S pulse_floor() scan 8 offsets at a time using ESP32-P4 PIE 128-bit SIMD.
// Prototype: const uint8_t *modes_scan_pie(const uint8_t *p, const uint8_t *end);
// Contract:
//   - a0 (p): 16-byte aligned pointer inside modes_t.magnitude[1024], with p + 15 <= end.
//   - a1 (end): inclusive upper bound for candidate offsets; at least 47 bytes from p must be readable
//     (guaranteed because scan() requires available >= minimum >= 154).
//   - Evaluates the exact equivalence of all four pulse_floor() gates across 8 consecutive offsets:
//       3 * min(m[0]+m[1], 2*m[3], 2*m[9], m[11]+m[12]) > m[5]+m[6]+m[7]+m[14]+m[16]+m[18] + 12.
//   - Returns the start of the first 8-offset window containing a passing lane, or the first
//     16-byte aligned p where p + 15 > end.

    .section .rodata.modes_scan_pie, "a"
    .balign 4
.Lconst_12:
    .half 12

// Evaluate all four pulse_floor() gates for the 8 offsets represented by q6 (bytes 0..15)
// and q7 (bytes 16..31), with constant 12 in q5. Writes 0 to a4 if all 8 offsets fail, or
// 0xFFFF if any offset passes. Preserves q4, q5, q6, q7.
.macro EVAL8
    // k = 0 -> q0 = u16(m[0..7])
    esp.orq              q0, q6, q6
    esp.xorq             q1, q1, q1
    esp.vzip.8           q0, q1
    // k = 1 -> q1 = u16(m[1..8]), q2 = u16(m[9..16])
    li                   a4, 1
    esp.movx.w.sar.bytes a4
    esp.src.q            q1, q6, q7
    esp.xorq             q2, q2, q2
    esp.vzip.8           q1, q2
    esp.vadd.u16         q0, q0, q1        // A = m[0] + m[1]
    esp.vadd.u16         q2, q2, q2        // C = 2 * m[9]
    esp.vmin.u16         q0, q0, q2        // min(A, C)
    // k = 3 -> q1 = u16(m[3..10]), q2 = u16(m[11..18])
    li                   a4, 3
    esp.movx.w.sar.bytes a4
    esp.src.q            q1, q6, q7
    esp.xorq             q2, q2, q2
    esp.vzip.8           q1, q2
    esp.vadd.u16         q1, q1, q1        // B = 2 * m[3]
    esp.vmin.u16         q0, q0, q1        // min(A, B, C)
    // k = 12 -> q1 = u16(m[12..19])
    li                   a4, 12
    esp.movx.w.sar.bytes a4
    esp.src.q            q1, q6, q7
    esp.xorq             q3, q3, q3
    esp.vzip.8           q1, q3
    esp.vadd.u16         q2, q2, q1        // D = m[11] + m[12]
    esp.vmin.u16         q0, q0, q2        // M = min(A, B, C, D)
    esp.vadd.u16         q1, q0, q0        // 2 * M
    esp.vadd.u16         q0, q0, q1        // 3 * M
    // k = 6 -> q1 = u16(m[6..13]), q2 = u16(m[14..21])
    li                   a4, 6
    esp.movx.w.sar.bytes a4
    esp.src.q            q1, q6, q7
    esp.xorq             q2, q2, q2
    esp.vzip.8           q1, q2
    esp.vadd.u16         q1, q1, q2        // m[6] + m[14]
    // k = 5 -> q2 = u16(m[5..12])
    li                   a4, 5
    esp.movx.w.sar.bytes a4
    esp.src.q            q2, q6, q7
    esp.xorq             q3, q3, q3
    esp.vzip.8           q2, q3
    esp.vadd.u16         q1, q1, q2        // + m[5]
    // k = 7 -> q2 = u16(m[7..14])
    li                   a4, 7
    esp.movx.w.sar.bytes a4
    esp.src.q            q2, q6, q7
    esp.xorq             q3, q3, q3
    esp.vzip.8           q2, q3
    esp.vadd.u16         q1, q1, q2        // + m[7]
    // k = 16 -> q2 = u16(m[16..23])
    esp.orq              q2, q7, q7
    esp.xorq             q3, q3, q3
    esp.vzip.8           q2, q3
    esp.vadd.u16         q1, q1, q2        // + m[16]
    // k = 18 -> q2 = u16(m[18..25]) from q7 shifted by 2
    li                   a4, 2
    esp.movx.w.sar.bytes a4
    esp.src.q            q2, q7, q7
    esp.xorq             q3, q3, q3
    esp.vzip.8           q2, q3
    esp.vadd.u16         q1, q1, q2        // + m[18] = quiet
    esp.vadd.u16         q1, q1, q5        // T = quiet + 12
    esp.vcmp.gt.u16      q0, q0, q1        // 0xFFFF in passing lanes, 0 otherwise
    esp.max.u16.a        q0, a4            // a4 != 0 iff any of the 8 lanes passed
.endm

    .section .text.modes_scan_pie, "ax"
    .option push
    .option norvc
    .global modes_scan_pie
    .type modes_scan_pie, @function
    .balign 4
modes_scan_pie:
    // Broadcast 12 into all 8 u16 lanes of q5.
    la                   a4, .Lconst_12
    esp.vldbc.16.ip      q5, a4, 0
    // Limit pointer: continue while p <= end - 15 (16 full offsets remain).
    addi                 a3, a1, -15
    // Rolling 16-byte aligned load cursor starts at p.
    mv                   a2, a0
    esp.vld.128.ip       q6, a2, 16        // p[0..15]
    esp.vld.128.ip       q7, a2, 16        // p[16..31]

.Lscan_loop:
    // Evaluate offsets p[0..7].
    EVAL8
    bnez                 a4, .Lret_p
    // Fetch p[32..47] once per 16 offsets and slide the window by 8 bytes.
    esp.vld.128.ip       q4, a2, 16
    li                   a4, 8
    esp.movx.w.sar.bytes a4
    esp.src.q            q6, q6, q7        // p[8..23]
    esp.src.q            q7, q7, q4        // p[24..39]
    // Evaluate offsets p[8..15].
    EVAL8
    bnez                 a4, .Lret_p8
    // Slide another 8 bytes to align on p + 16: q6 = p[16..31], q7 = p[32..47].
    li                   a4, 8
    esp.movx.w.sar.bytes a4
    esp.src.q            q6, q6, q7
    esp.orq              q7, q4, q4
    addi                 a0, a0, 16
    bleu                 a0, a3, .Lscan_loop
.Lret_p:
    ret
.Lret_p8:
    addi                 a0, a0, 8
    ret
    .size modes_scan_pie, .-modes_scan_pie
    .option pop
