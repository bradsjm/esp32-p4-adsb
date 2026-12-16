# ESP32-P4 software autogain — technical design

Revision 1.1 · 2026-12-16 · Bench qualification required before deployment

## 1. Scope and reference

Implement GAIN-01 through GAIN-03 in [the receiver TDS](TDS.md) for a Blog V3 R860, 1090 MHz filter and 2.4 MS/s CU8 input. Adjust the manual tuner gain locally. Keep RTL digital AGC and tuner hardware AGC off. Do not use aircraft counts, network status, SD storage or flash writes in the feedback loop. Keep the decoder's existing magnitude approximation and the Beast wire format.

Reference: wiedehopf/readsb at `e970d08b560a0d87dd515571865d07a401907f86` ([defaults](https://github.com/wiedehopf/readsb/blob/e970d08b560a0d87dd515571865d07a401907f86/readsb.c#L1636-L1685), [CU8 conversion](https://github.com/wiedehopf/readsb/blob/e970d08b560a0d87dd515571865d07a401907f86/convert.c#L45-L57), [statistics](https://github.com/wiedehopf/readsb/blob/e970d08b560a0d87dd515571865d07a401907f86/demod_2400.c#L355-L404), [control](https://github.com/wiedehopf/readsb/blob/e970d08b560a0d87dd515571865d07a401907f86/readsb.c#L853-L949)). Compare with `READSB_GAIN=auto`, not Ultrafeeder's legacy `autogain` script. Confirm the Pi configuration separately.

This is a functional equivalent, not an exact replay of readsb's decisions. Measure all consecutive windows instead of selecting them during preamble scanning. Start at the supported step nearest 40.2 dB, not 30 dB, unless a Pi baseline specifies another initial value. Replace the startup multiplier, double reductions and synthetic 59 dB hardware AGC step with adjacent manual steps. Require consecutive quiet intervals. These choices limit control transfers and avoid switching gain mechanisms.

## 2. Modes and ownership

- **Fixed (default):** Apply the initial step. Do not compute gain statistics or submit subsequent changes.
- **Shadow:** Measure and report the next recommended step relative to the actual fixed setting. Never treat recommendations as applied changes.
- **Automatic (bench only):** Allow one change at a time. Do not deploy until section 5 passes.

The DSP task owns measurement state. It processes the existing application-owned blocks once. Do not measure mirrored overlap, queue duplicates or settling samples. The receiver control task owns the driver and the gain ladder. Use the ordered, nominal tenths-of-a-dB values from `esp_rtl_sdr_get_tuner_gains()`. The installed tuner reported 29 steps from 0 to 496. Suppress requests beyond either end. No new I/Q queue is required.

A USB callback must not wait for the DSP or submit a control transfer. Transfer only bounded state between tasks. Invalidate decisions from a previous stream, gain or discontinuity. A slow UART operation must not delay confirmation timeouts. Keep five-second status reports separate from the decision cadence.

## 3. Measurement and policy

For each byte pair, normalize each component as `(byte − 127.5) / 127.5`. Use the readsb magnitude `round(65535 × min(1, sqrt(I² + Q²)))`. Reflect symmetric input values into a 256 × 256 table of 16-bit magnitudes (128 KiB internal RAM in shadow and automatic builds). Index it with one aligned, alias-safe 16-bit read from the decoder queue. The folded 32 KiB table exceeded the timing target. Build the table before capture. No floating point is needed per sample.

Sum 56 magnitudes in 32 bits (maximum 3,669,960). Carry an incomplete window across contiguous transfers. At 21,429 complete windows (1,200,024 complex samples, 500.01 ms), evaluate the following counters. Keep strict comparisons at equality.

| Counter | Test on window sum | Threshold origin |
|---|---|---|
| Low | `< 64,736` | 56 × 34² |
| Below high | `< 72,576` | 56 × 36² |
| Loud | `> 3,306,744` | 56 × 243² |

Apply the first matching rule:

1. For any loud window, reduce one step. Report more than five as severe overload.
2. If at most 214 windows are below high (less than 1%), reduce one step.
3. If fewer than 1,072 windows are low (not above 5%), hold and clear the quiet timer.
4. Otherwise count a quiet interval. Increase one step during the first four complete intervals, or after 30 consecutive quiet intervals. With more than one outstanding loud reduction, use three quiet intervals instead.

Clear the quiet timer on a reduction, increase or loss of continuity. Count only applied loud reductions toward fast recovery. Bound that count by the ladder length. Retire one credit per applied increase. Do not restart the startup allowance on each change. Reset partial measurements on every gap. Do not infer a quiet channel from a stalled stream.

## 4. Application and failure handling

The [v0.99 API](https://github.com/hardcoreerik/esp-rtl-sdr/blob/v0.99/docs/API.md) accepts asynchronous control requests. Neither `ESP_OK` nor a requested-value getter confirms application. The [pinned implementation](https://github.com/hardcoreerik/esp-rtl-sdr/blob/f24844cf579fab1b74137edc80901f1c502cc478/src/esp_rtl_sdr.cpp#L3031-L3046) updates the manual gain label after successful register writes. This is driver evidence, not independent RF calibration. Pair each legacy label with the following `IQ_BLOCK_EX` metadata for the same slot. The driver drains the bulk pipe and resets the FIFO. Require `ACQ_CONTROL` in a successful epoch and a matching label, including at zero. Never accept an unqualified zero as startup confirmation.

1. Fence the previous sample generation before the control request. Reject in-flight or stale blocks and pending recommendations. On unknown loss, apply TIME-03: invalidate queued Beast output, close the old connection and start a new sample clock. Never join frames across a change. Do not reset timing on a network outage alone.
2. Submit the selected manual step once. Require fresh, complete, unflagged blocks at the requested gain, frequency and rate after application. Validate transitions including the zero label against the pinned driver. If control certainty is lost, reject the data.
3. Exclude at least six consecutive 16 KiB blocks (20.48 ms) at the matching setting. Restart settling on bad data. This is a provisional margin, not a measured RF settling time.
4. After confirmation, report the new step and resume measurement. Keep the last confirmed step in RAM. On a failed request or a one-second confirmation timeout, stop automatic adjustment and attempt one bounded return to the last confirmed setting. Do not publish uncertain samples. If recovery fails, stop output and report the fault. Terminal detach always stops this single-session probe.

Report mode, current and target gain, decisions, counter values, transition and failure counts, excluded blocks and measurement time. Distinguish planned interruptions from unrelated loss. Keep the existing USB, DSP and network counters.

## 5. Verification and rollback

1. Compare all 65,536 CU8 pairs against an independent readsb conversion. Check decision boundaries, split windows, startup, recovery, limits and invalidation with generated data.
2. Measure the cost on the P4 with the existing DSP load. Target at most 200 µs mean additional work per 8,192 pairs. Require no new drops. Compare with the 3,413 µs input period.
3. Exercise both directions around 40.2 dB with the RTL counter pattern. Record gain labels, callback spacing, sequence breaks, errors and byte mismatches. Check elapsed throughput too: a modulo-256 counter cannot detect a whole lost transfer. Do not send test data to Ultrafeeder.
4. Run shadow mode with live RF and 5 GHz traffic. Verify that recommendations never change the tuner. Test automatic mode on an isolated bench only. Confirm settling, timeout and detach handling. Treat unproven continuity as a new epoch, not a continuous stream.
5. Before deployment compare fixed and automatic reception under comparable outdoor conditions. Measure valid DF17/18, positions, range, adjustment rate, USB losses and Beast reconnects. Reject automatic deployment if adjustment causes repeated feed interruptions or a material reception regression.

Save and verify the running image before flashing a bench build. Restore that exact application after the tests. Reprovision Wi-Fi in RAM and verify fresh Beast delivery. Leave fixed mode as the fallback. Do not change the bootloader, partition table or Ultrafeeder configuration.
