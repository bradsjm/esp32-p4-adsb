// Count rail-clipped CU8 pairs (I or Q equal to 0 or 255) using ESP32-P4 PIE 128-bit SIMD.
// Prototype: unsigned gain_clip_pie(const uint8_t *iq, unsigned blocks16);
// Contract:
//   - a0 (iq): CU8 input pointer, any byte alignment. When unaligned, caller must leave at
//     least 8 trailing pairs beyond blocks16 * 16 so the final aligned 16-byte load stays in bounds.
//   - a1 (blocks16): number of 16-pair blocks to inspect (must be >= 1).
//   - Returns exact count of pairs with I==0 || I==255 || Q==0 || Q==255 in a0.

    .section .rodata.gain_clip_pie, "a"
    .balign 4
.Lconst_255:
    .byte 255

// Accumulate clipped-pair count from mask register q2 (0xFF per clipped lane, 0x00 otherwise)
// into a2, using a3 = 0x01010101 and scratch a5.
.macro COUNT_MASK
    esp.movi.32.a   q2, a5, 0
    and             a5, a5, a3
    mul             a5, a5, a3
    srli            a5, a5, 24
    add             a2, a2, a5
    esp.movi.32.a   q2, a5, 1
    and             a5, a5, a3
    mul             a5, a5, a3
    srli            a5, a5, 24
    add             a2, a2, a5
    esp.movi.32.a   q2, a5, 2
    and             a5, a5, a3
    mul             a5, a5, a3
    srli            a5, a5, 24
    add             a2, a2, a5
    esp.movi.32.a   q2, a5, 3
    and             a5, a5, a3
    mul             a5, a5, a3
    srli            a5, a5, 24
    add             a2, a2, a5
.endm

    .section .text.gain_clip_pie, "ax"
    .option push
    .option norvc
    .global gain_clip_pie
    .type gain_clip_pie, @function
    .balign 4
gain_clip_pie:
    // q6 = all 0s, q7 = all 255s.
    esp.xorq        q6, q6, q6
    la              a4, .Lconst_255
    esp.vldbc.8.ip  q7, a4, 0
    // a2 accumulates total clipped pairs; a3 holds 0x01010101 for 4-byte horizontal sum.
    li              a2, 0
    li              a3, 0x01010101
    // Select aligned or unaligned streaming load path once.
    andi            a4, a0, 15
    bnez            a4, .Lclip_unaligned

.Lclip_aligned_loop:
    esp.vld.128.ip  q0, a0, 16
    esp.vld.128.ip  q1, a0, 16
    esp.vunzip.8    q0, q1
    esp.vmin.u8     q2, q0, q1
    esp.vmax.u8     q3, q0, q1
    esp.vcmp.eq.u8  q2, q2, q6
    esp.vcmp.eq.u8  q3, q3, q7
    esp.orq         q2, q2, q3
    esp.max.u8.a    q2, a4
    bnez            a4, .Lclip_aligned_hit
.Lclip_aligned_next:
    addi            a1, a1, -1
    bnez            a1, .Lclip_aligned_loop
    mv              a0, a2
    ret
.Lclip_aligned_hit:
    COUNT_MASK
    j               .Lclip_aligned_next

.Lclip_unaligned:
    // Prime q4 with the aligned 16-byte chunk containing iq[0] and record SAR_BYTE = iq & 15.
    esp.ld.128.usar.ip q4, a0, 0
    andi            a0, a0, -16
    addi            a0, a0, 16

.Lclip_unaligned_loop:
    esp.vld.128.ip  q5, a0, 16
    esp.src.q       q0, q4, q5
    esp.vld.128.ip  q4, a0, 16
    esp.src.q       q1, q5, q4
    esp.vunzip.8    q0, q1
    esp.vmin.u8     q2, q0, q1
    esp.vmax.u8     q3, q0, q1
    esp.vcmp.eq.u8  q2, q2, q6
    esp.vcmp.eq.u8  q3, q3, q7
    esp.orq         q2, q2, q3
    esp.max.u8.a    q2, a4
    bnez            a4, .Lclip_unaligned_hit
.Lclip_unaligned_next:
    addi            a1, a1, -1
    bnez            a1, .Lclip_unaligned_loop
    mv              a0, a2
    ret
.Lclip_unaligned_hit:
    COUNT_MASK
    j               .Lclip_unaligned_next
    .size gain_clip_pie, .-gain_clip_pie
    .option pop
