// Convert blocks of 16 CU8 pairs to mirrored magnitudes using ESP32-P4 PIE 128-bit SIMD.
// Prototype: void modes_mag_pie(const uint8_t *iq, uint8_t *out, unsigned blocks16);
// Contract:
//   - a0 (iq): CU8 input pointer, any byte alignment. When unaligned, caller must leave at
//     least 8 trailing pairs beyond blocks16 * 16 so the final aligned 16-byte load stays in bounds.
//   - a1 (out): 16-byte aligned destination inside modes_t.magnitude; mirror is at out + 512.
//   - a2 (blocks16): number of 16-pair blocks to convert (must be >= 1).

    .section .rodata.modes_mag_pie, "a"
    .balign 4
.Lconst_128:
    .byte 128
.Lconst_3:
    .byte 3

    .section .text.modes_mag_pie, "ax"
    .option push
    .option norvc
    .global modes_mag_pie
    .type modes_mag_pie, @function
    .balign 4
modes_mag_pie:
    // Broadcast 128 into q7 for exact unsigned |u - 128| = max(u, 128) - min(u, 128).
    la              a4, .Lconst_128
    esp.vldbc.8.ip  q7, a4, 0
    // Broadcast 3 into q6 and set SAR = 3 so esp.vmul.u8 computes (3 * low) >> 3.
    la              a4, .Lconst_3
    esp.vldbc.8.ip  q6, a4, 0
    li              a4, 3
    esp.movx.w.sar  a4
    // Mirror writes sit 512 bytes ahead, preserving 16-byte alignment.
    addi            a3, a1, 512
    // Branch once on input alignment to avoid shift-concatenate overhead on aligned blocks.
    andi            a4, a0, 15
    bnez            a4, .Lunaligned

    esp.lp.setup    0, a2, .Laligned_end
    esp.vld.128.ip  q0, a0, 16
    esp.vld.128.ip  q1, a0, 16
    esp.vunzip.8    q0, q1
    esp.vmax.u8     q2, q0, q7
    esp.vmin.u8     q3, q0, q7
    esp.vsub.u8     q0, q2, q3
    esp.vmax.u8     q2, q1, q7
    esp.vmin.u8     q3, q1, q7
    esp.vsub.u8     q1, q2, q3
    esp.vmax.u8     q2, q0, q1
    esp.vmin.u8     q3, q0, q1
    esp.vmul.u8     q3, q3, q6
    esp.vadd.u8     q2, q2, q3
    esp.vst.128.ip  q2, a1, 16
.Laligned_end:
    esp.vst.128.ip  q2, a3, 16
    ret

.Lunaligned:
    // Prime q4 with the aligned 16-byte chunk containing iq[0] and record SAR_BYTE = iq & 15.
    esp.ld.128.usar.ip q4, a0, 0
    // Advance a0 to the next strictly 16-byte aligned chunk for subsequent vector loads.
    andi            a0, a0, -16
    addi            a0, a0, 16

    esp.lp.setup    0, a2, .Lunaligned_end
    esp.vld.128.ip  q5, a0, 16
    esp.src.q       q0, q4, q5
    esp.vld.128.ip  q4, a0, 16
    esp.src.q       q1, q5, q4
    esp.vunzip.8    q0, q1
    esp.vmax.u8     q2, q0, q7
    esp.vmin.u8     q3, q0, q7
    esp.vsub.u8     q0, q2, q3
    esp.vmax.u8     q2, q1, q7
    esp.vmin.u8     q3, q1, q7
    esp.vsub.u8     q1, q2, q3
    esp.vmax.u8     q2, q0, q1
    esp.vmin.u8     q3, q0, q1
    esp.vmul.u8     q3, q3, q6
    esp.vadd.u8     q2, q2, q3
    esp.vst.128.ip  q2, a1, 16
.Lunaligned_end:
    esp.vst.128.ip  q2, a3, 16
    ret
    .size modes_mag_pie, .-modes_mag_pie
    .option pop
