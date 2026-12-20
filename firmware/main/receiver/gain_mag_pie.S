// Convert CU8 IQ pairs to readsb 16-bit magnitudes while counting rail clips, and sum 56-sample windows.
// Prototypes:
//   unsigned gain_mag_pie(const uint8_t *iq, uint16_t *dst, const uint16_t *table, unsigned blocks16);
//   unsigned gain_sum56_pie(const uint16_t *p);
// Contracts:
//   gain_mag_pie:
//     - a0 (iq): CU8 input pointer, any byte alignment. When unaligned, caller must leave at
//       least 8 trailing pairs beyond blocks16 * 16 so the final aligned 16-byte load stays in bounds.
//     - a1 (dst): 2-byte aligned uint16_t output buffer for blocks16 * 16 magnitudes.
//     - a2 (table): 32 KiB symmetric quadrant table (128 * 128 uint16_t entries).
//     - a3 (blocks16): number of 16-pair blocks to convert (must be >= 1).
//     - Returns exact count of pairs with I==0 || I==255 || Q==0 || Q==255 in a0.
//   gain_sum56_pie:
//     - a0 (p): 2-byte aligned pointer to 56 uint16_t values, with at least 8 trailing uint16_t
//       elements readable so the final aligned 16-byte load stays in bounds.
//     - Returns exact unsigned sum of p[0..55] in a0.

    .section .rodata.gain_mag_pie, "a"
    .balign 4
.Lconst_255:
    .byte 255

// Accumulate clipped-pair count from mask register q2 (0xFF per clipped lane, 0x00 otherwise)
// into a4, using scratch a5 and a6.
.macro COUNT_MASK
    li              a6, 0x01010101
    esp.movi.32.a   q2, a5, 0
    and             a5, a5, a6
    mul             a5, a5, a6
    srli            a5, a5, 24
    add             a4, a4, a5
    esp.movi.32.a   q2, a5, 1
    and             a5, a5, a6
    mul             a5, a5, a6
    srli            a5, a5, 24
    add             a4, a4, a5
    esp.movi.32.a   q2, a5, 2
    and             a5, a5, a6
    mul             a5, a5, a6
    srli            a5, a5, 24
    add             a4, a4, a5
    esp.movi.32.a   q2, a5, 3
    and             a5, a5, a6
    mul             a5, a5, a6
    srli            a5, a5, 24
    add             a4, a4, a5
.endm

// Interleave four quadrant-table lookups from 16-bit byte offsets stored on the stack.
.macro LOOKUP4 off, dst_off
    lhu             t0, (\off + 0)(sp)
    lhu             t1, (\off + 2)(sp)
    lhu             t2, (\off + 4)(sp)
    lhu             t3, (\off + 6)(sp)
    add             t0, a2, t0
    add             t1, a2, t1
    add             t2, a2, t2
    add             t3, a2, t3
    lhu             t4, 0(t0)
    lhu             t5, 0(t1)
    lhu             t6, 0(t2)
    lhu             a6, 0(t3)
    sh              t4, (\dst_off + 0)(a1)
    sh              t5, (\dst_off + 2)(a1)
    sh              t6, (\dst_off + 4)(a1)
    sh              a6, (\dst_off + 6)(a1)
.endm

// Fold 16 I/Q pairs in q0/q1 into [0..127], detect rail clips, pack 16 byte offsets and emit 16 magnitudes.
.macro CONVERT16 hit_label, resume_label
    esp.vunzip.8    q0, q1
    // Fold u in [0..255] to min(u, 255 - u) in [0..127] without branches.
    esp.xorq        q2, q0, q7
    esp.vmin.u8     q0, q0, q2
    esp.xorq        q3, q1, q7
    esp.vmin.u8     q1, q1, q3
    // A folded coordinate is zero iff the original channel hit rail 0 or 255.
    esp.vmin.u8     q2, q0, q1
    esp.vcmp.eq.u8  q2, q2, q6
    esp.max.u8.a    q2, a5
    bnez            a5, \hit_label
\resume_label:
    // Pack little-endian byte offset (fold(I) << 8) | (fold(Q) << 1) into q1 (0..7) and q0 (8..15).
    esp.vadd.u8     q1, q1, q1
    esp.vzip.8      q1, q0
    mv              a5, sp
    esp.vst.128.ip  q1, a5, 16
    esp.vst.128.ip  q0, a5, 16
    LOOKUP4         0, 0
    LOOKUP4         8, 8
    LOOKUP4         16, 16
    LOOKUP4         24, 24
    addi            a1, a1, 32
.endm

    .section .text.gain_mag_pie, "ax"
    .option push
    .option norvc
    .global gain_mag_pie
    .type gain_mag_pie, @function
    .balign 4
gain_mag_pie:
    // Reserve 32 bytes of 16-byte aligned scratch on the stack for the 16 packed byte offsets.
    addi            sp, sp, -32
    // q6 = all 0s, q7 = all 255s.
    esp.xorq        q6, q6, q6
    la              a5, .Lconst_255
    esp.vldbc.8.ip  q7, a5, 0
    // a4 accumulates total clipped pairs.
    li              a4, 0
    // Select aligned or unaligned streaming load path once.
    andi            a5, a0, 15
    bnez            a5, .Lmag_unaligned

.Lmag_aligned_loop:
    esp.vld.128.ip  q0, a0, 16
    esp.vld.128.ip  q1, a0, 16
    CONVERT16       .Lmag_aligned_hit, .Lmag_aligned_resume
    addi            a3, a3, -1
    bnez            a3, .Lmag_aligned_loop
    mv              a0, a4
    addi            sp, sp, 32
    ret
.Lmag_aligned_hit:
    COUNT_MASK
    j               .Lmag_aligned_resume

.Lmag_unaligned:
    // Prime q4 with the aligned 16-byte chunk containing iq[0] and record SAR_BYTE = iq & 15.
    esp.ld.128.usar.ip q4, a0, 0
    andi            a0, a0, -16
    addi            a0, a0, 16

.Lmag_unaligned_loop:
    esp.vld.128.ip  q5, a0, 16
    esp.src.q       q0, q4, q5
    esp.vld.128.ip  q4, a0, 16
    esp.src.q       q1, q5, q4
    CONVERT16       .Lmag_unaligned_hit, .Lmag_unaligned_resume
    addi            a3, a3, -1
    bnez            a3, .Lmag_unaligned_loop
    mv              a0, a4
    addi            sp, sp, 32
    ret
.Lmag_unaligned_hit:
    COUNT_MASK
    j               .Lmag_unaligned_resume
    .size gain_mag_pie, .-gain_mag_pie

// Widen 8 uint16_t lanes in q0 into two 4x uint32_t vectors and accumulate into q2.
.macro ACCUM8 prev, curr
    esp.vld.128.ip  \curr, a0, 16
    esp.src.q       q0, \prev, \curr
    esp.xorq        q1, q1, q1
    esp.vzip.16     q0, q1
    esp.vadd.u32    q2, q2, q0
    esp.vadd.u32    q2, q2, q1
.endm

    .global gain_sum56_pie
    .type gain_sum56_pie, @function
    .balign 4
gain_sum56_pie:
    // Zero the 4x uint32_t lane accumulator and prime unaligned streaming loads.
    esp.xorq        q2, q2, q2
    esp.ld.128.usar.ip q4, a0, 0
    andi            a0, a0, -16
    addi            a0, a0, 16
    // Accumulate 7 vectors of 8 uint16_t values (56 samples total).
    ACCUM8          q4, q5
    ACCUM8          q5, q4
    ACCUM8          q4, q5
    ACCUM8          q5, q4
    ACCUM8          q4, q5
    ACCUM8          q5, q4
    ACCUM8          q4, q5
    // Reduce the four 32-bit accumulator lanes to a scalar sum in a0.
    esp.movi.32.a   q2, a0, 0
    esp.movi.32.a   q2, a1, 1
    esp.movi.32.a   q2, a2, 2
    esp.movi.32.a   q2, a3, 3
    add             a0, a0, a1
    add             a2, a2, a3
    add             a0, a0, a2
    ret
    .size gain_sum56_pie, .-gain_sum56_pie
    .option pop
