# ESP32-P4 software autogain — technical design

Revision 1.3 · 2026-12-16 · Bench qualification required before deployment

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

The [v0.99 API](https://github.com/hardcoreerik/esp-rtl-sdr/blob/v0.99/docs/API.md) accepts asynchronous control requests. Neither `ESP_OK` nor a requested-value getter confirms application. The [pinned implementation](https://github.com/hardcoreerik/esp-rtl-sdr/blob/f24844cf579fab1b74137edc80901f1c502cc478/src/esp_rtl_sdr.cpp#L3031-L3046) updates the manual gain label after successful register writes. This is driver evidence, not independent RF calibration. Pair each legacy label with the following `IQ_BLOCK_EX` metadata for the same slot. Use the conservative path for startup. It drains the bulk pipe and resets the FIFO. Require a successful `ACQ_CONTROL` epoch and the initial label, including at zero. Automatic mode then uses the continuous driver in section 6.

1. Before a live request, invalidate pending gain measurements. Require the next successful live write number (`gain_serial`) and the target label together. Capture both under the driver’s metrics lock. Slots completed during programming are uncertain. A queued request, stale label or read of the requested value cannot confirm a write.
2. Exclude all transitional blocks and six consecutive complete, unflagged 16 KiB blocks at the matching setting. Restart the guard on invalid data. This 20.48 ms margin is provisional. Discard pending decoder overlap at a gap. Do not use excluded blocks for measurement or output.
3. Use the acquisition sample index relative to the current clock origin. Count five 12 MHz ticks per observed pair, including excluded pairs. Keep the Beast socket when the epoch, sequence and indices agree. A known delivery loss must match both the skipped sequence count and the metadata loss count. On uncertain continuity apply TIME-03: retire queued output, close the old socket, reset timing and guard the new input. A network outage alone does not reset timing.
4. Stop this one-shot session on rejection, detach or failure to confirm within one second. Do not queue a fallback over a potentially unfinished write. Restore fixed gain by restarting with the verified application, not by trusting a cached setting after a failed transfer.

Report mode, current and target gain, decisions, counter values, transition and failure counts, excluded blocks and measurement time. Distinguish planned interruptions from unrelated loss. Keep the existing USB, DSP and network counters.

## 5. Verification and rollback

1. Compare all 65,536 CU8 pairs against an independent readsb conversion. Check decision boundaries, split windows, startup, recovery, limits and invalidation with generated data.
2. Measure the cost on the P4 with the existing DSP load. Target at most 200 µs mean additional work per 8,192 pairs. Require no new drops. Compare with the 3,413 µs input period.
3. Exercise both directions around 40.2 dB with the RTL counter pattern. Record gain labels, callback spacing, sequence breaks, errors and byte mismatches. Check elapsed throughput too: a modulo-256 counter cannot detect a whole lost transfer. Do not send test data to Ultrafeeder.
4. Run shadow mode with live RF and 5 GHz traffic. Verify that recommendations never change the tuner. Test automatic mode on an isolated bench only. Confirm settling, timeout and detach handling. Treat unproven continuity as a new epoch, not a continuous stream.
5. Before deployment compare fixed and automatic reception under comparable outdoor conditions. Measure valid DF17/18, positions, range, adjustment rate, USB losses and Beast reconnects. Reject automatic deployment if adjustment causes repeated feed interruptions or a material reception regression.

Save and verify the running image before flashing a bench build. Restore that exact application after the tests. Reprovision Wi-Fi in RAM and verify fresh Beast delivery. Leave fixed mode as the fallback. Do not change the bootloader, partition table or Ultrafeeder configuration.

## 6. Bench integration

The source is in [components/autogain](../components/autogain/). `autogain.c` implements the meter and policy. `gain_radio.c` implements the single-session probe adapter. The local `spikes/hardware-qualification/` project is excluded from Git. The [integration patch](../components/autogain/hardware-qualification.patch) records the changes to that project; it does not supply the original project. It is already applied in this workspace. For an unmodified copy of the same probe, run `git apply --check components/autogain/hardware-qualification.patch` from the repository root, then `git apply components/autogain/hardware-qualification.patch`.

Use the RF build in [SPIKE-RESULTS.md](SPIKE-RESULTS.md) with ESP-IDF 5.5.4, `SOAK=ON`, `CONFIG_ADSB_COUNTER_SOAK` off and a fresh SDKCONFIG for each mode. Select one of `CONFIG_P4_GAIN_FIXED=y` (default), `CONFIG_P4_GAIN_SHADOW=y` or `CONFIG_P4_GAIN_AUTO=y`. For automatic mode, leave `CONFIG_BEAST_HOST` empty or use a dedicated listener on `CONFIG_BEAST_PORT=39004`. The build rejects other ports with a nonempty address. The port check does not verify the service. Never point this test at Ultrafeeder.

For this integration, use a clean driver at `f24844cf579fab1b74137edc80901f1c502cc478`. From the driver root, apply [v099.patch](../experiments/live-gain/v099.patch) and then [continuous-v099.patch](../components/autogain/continuous-v099.patch) with `git apply`. These replace the probe’s earlier `rtl2832.patch`. Rebuild the driver and application together: the second patch appends a field to the legacy block. Automatic mode selects `CONFIG_ADSB_LIVE_GAIN_SPIKE`. The standalone section 8 experiment uses only the first patch. Fixed and shadow builds can use the normal Beast destination.

In the five-second `AGC` report, `gain`, `target` and `next` are confirmed, requested and recommended tenths of a dB. `-1` means unavailable. `reason` is 0 hold, 1 quiet, 2 noisy, 3 loud or 4 severe. `high` counts windows **below** the high threshold. `changes` counts planned transitions after startup. `excluded` includes settling and rejected blocks. `mean_us` is the last complete 256-block mean. The DSP time already includes this work. The `resets` counter tracks sample clock retirement, not planned changes. DSP gaps include the initial guard. The RX `slots` field estimates peak filled-queue occupancy before enqueue. A failed change reports `stopped=1` and no confirmed gain.

## 7. Original drain-and-restart results — 2026-12-16

**Bench only.** The following results do not establish an outdoor gain setting or a sensitivity improvement.

- **USB counter.** All 17 manual writes at 38.6, 40.2 and 42.1 dB produced a successful control epoch, the requested label and one sequence break each. The maximum callback interval rose from 3.467 ms to 27.452 ms. Only 16 of 17 changes produced a counter mismatch. The modulo-256 test alone missed one interruption. A second run included 0.9 → 0 → 0.9 dB with successful epochs at all three steps. The label alone cannot distinguish zero from unknown.
- **Timing.** On the 400 MHz P4, the folded lookup took 301 µs initially and 243 µs with index tables in the counter probe. The optimized folded table took about 254 µs in the RF decoder. An unaligned full-table counter trial took 212 µs. Aligned pair reads in the decoder met the 200 µs mean target, at the cost of 96 KiB more table storage than the folded design.
- **Automatic, no network destination.** By 10.05 s, the P4 had reduced gain from 40.2 to 15.7 dB in 13 steps. At 20.12 s it reported 13 decoder gaps, 14 USB sequence breaks including initialization, 98 excluded blocks, 72 valid frames (31 DF17/18), no USB errors, no decoder drops and no control faults. Reported gain measurement means were 127–133 µs. Each change caused a real interruption. This run does not establish that 15.7 dB is optimal.
- **Shadow, live 5 GHz.** At 60.50 s the P4 still reported 40.2 dB, suggested 38.6 dB, and had made no changes. It decoded 91 frames (53 DF17/18); the sender accepted 82, with nine lost before connection. One startup sequence break, no decoder gaps or drops, no USB errors and no Wi-Fi disconnects. Seven reported measurement means ranged from 165 to 173 µs. Peak measurement time was 945 µs. Peak DSP time including measurement was 2,451 µs. Minimum free internal memory was 119,327 bytes.
- **Build and host checks.** `idf.py build` succeeded for all three modes. A separate `idf.py reconfigure` rejected automatic mode with a nonempty destination. `git apply --check` passed against the original probe and reverse-check passed on the integrated copy. Temporary GCC C11 checks with undefined-behavior instrumentation matched all 65,536 CU8 values to the reference conversion, compared 10,649,600 generated samples including split windows, and checked threshold equality, startup, quiet streaks and credit limits. Simulated driver events checked stale observations, short transfers, zero gain, failed control flags, missed deadlines, request failure, bounded restoration, failed restoration and terminal detach. These checks do not reproduce physical USB faults or RTOS scheduling.

- **Rollback.** Restored and verified the original 831,952-byte application at `0x110000` (SHA-256 `189c18a916bd7ab24e0fed83f8429af45c0cd009e3428820a8dc450dd17209df`). After RAM provisioning, the original probe reported 40.2 dB, channel 36, four Beast records sent and none lost at 115.66 s. The new readsb socket on port 30004 showed 78 bytes in four data segments. This confirms transport, not per-message decoding at the server.

Before deployment, verify settling with a controlled RF input, exercise real fault and detach paths, and compare fixed versus automatic reception outdoors. The two short indoor runs sampled different traffic. Do not compare their raw frame totals as a sensitivity test. Keep the live receiver at fixed gain until stable reception and acceptable interruption rates are demonstrated.

## 8. Gain changes during continuous capture — 2026-12-16

**Bench result: keep USB transfers active. Use this patch alone only for the standalone experiment.** The [standalone experiment](../experiments/live-gain/) has no decoder, Wi-Fi or Beast sender. The experiment deliberately skips `ACQ_CONTROL` on successful manual steps. The original `gain_accept()` would wait for that flag and time out.

### Driver change

The [upstream sideband path](https://github.com/hardcoreerik/esp-rtl-sdr/blob/f24844cf579fab1b74137edc80901f1c502cc478/src/esp_rtl_sdr.cpp#L7147-L7207) drains the outstanding transfers, programs the tuner, resets the FIFO and starts a new acquisition epoch. Bypassing the drain and reset alone failed on the first 40.2 → 42.1 dB step. The device stalled the register `0x05` write on all three passes. The probe stopped delivery. This failure was distinct from four earlier endpoint-zero stalls during enumeration and setup.

The [bench patch](../experiments/live-gain/v099.patch) runs the driver's `kBlogV3TunerRepeaterOn` write and settle read before each live gain change. It then uses the original `0x05`, `0x07`, `0x0c` sequence. The first switch to manual mode, frequency changes, sample-rate changes and mixed requests retain the original path. Only isolated manual V3 gain changes at 1090 MHz, 2.4 MS/s with extended callback delivery qualify. The delivery task owns control. Bulk completions continue on the USB client task. The patch marks slots observed during a write as uncertain and publishes the new gain under the same short lock. A failed write does not confirm a new label. This single-run probe has no recovery loop.

### Measurements

Each run excluded 300 warmup blocks. It measured 2,048 fixed blocks before and after 64 changes of 96 blocks each. Each block contains 8,192 CU8 pairs. The sequence was 40.2 → 42.1 → 40.2 → 49.6 → 40.2 → 37.2 → 49.6 → 48.0 → 40.2 dB, repeated eight times. Values are nominal tuner settings.

| Measurement | RTL2832U counter | Indoor RF |
|---|---:|---:|
| Confirmed gain changes | 64/64 | 64/64 |
| Sequence, epoch or sample-index breaks | 0 | 0 |
| Counter mismatches in 167,772,160 bytes | 0 | Not applicable |
| USB errors, timeouts, short transfers, overruns and drops | 0 | 0 |
| Blocks marked uncertain during writes | 193 | 192 |
| Maximum interval between observed USB completions | 3.463 ms | 3.462 ms |
| Maximum interval between application callbacks | 16.401 ms | 11.743 ms |
| Samples/s before / during / after changes | 2,399,995 / 2,399,990 / 2,399,990 | 2,399,987 / 2,399,991 / 2,399,990 |

The counter repeats every 256 bytes. Sequence and sample-index checks detect missing host deliveries but cannot prove that the dongle never lost a multiple of 256 bytes. Rates use completion timestamps, not a calibrated RF clock. The result excludes a recurring interruption of the previous magnitude. It does not establish lossless operation under full load.

For each RF step, compare mean `(I−128)² + (Q−128)²` in the first eight matching blocks with the mean in matching blocks 33–64. The first block differed by at most 2.86%; all eight differed by at most 3.24%. Four blocks preceded the first matching label in each RF window. This is not a measurement of analog settling time. A 3.413 ms average can hide short clipping events. Ambient signals, including aircraft, were uncontrolled. Keep the six-block guard until a controlled signal test checks clipping and frame recovery.

### Integration decision and priorities

1. **Bound delayed delivery first.** Six [driver slots](https://github.com/hardcoreerik/esp-rtl-sdr/blob/f24844cf579fab1b74137edc80901f1c502cc478/src/esp_rtl_sdr.cpp#L81) hold at most 20.48 ms of samples if empty. A single 25 ms retry delay already exceeds that. Test the live path with DSP and 5 GHz traffic, instrument queue occupancy and force a failed write. Stop on uncertain control rather than retrying while the delivery queue fills.
2. **Reduce tuner transactions.** The [gain ladder](https://github.com/hardcoreerik/esp-rtl-sdr/blob/f24844cf579fab1b74137edc80901f1c502cc478/private/gain_r820t2.hpp) changes just one of `0x05` and `0x07` on 27 of 28 adjacent steps. `0x0c` is constant in this manual sequence. Compare writes against the driver's valid register shadow. Keep the repeater sequence. Force full programming after startup, reinitialization, uncertain state or a failed write. This is an opportunity, not a measured speedup.
3. **Measure reception independently of CPU load.** Compare the V3 boot filter with explicit 2.4 MHz and 1.8 MHz [bandwidth plans](https://github.com/hardcoreerik/esp-rtl-sdr/blob/f24844cf579fab1b74137edc80901f1c502cc478/private/measured_tuner_bandwidth.hpp#L52-L102) at fixed sample rate and gain. Each plan also changes the intermediate frequency. Use the complete driver transaction and a new epoch, not individual filter writes. Compare CRC-valid DF17/18, weak-signal recovery and clipping against a simultaneous reference. Do not infer better sensitivity from lower noise power.
4. **Remove duplicate work before changing buffer ownership.** The qualification callback scans every CU8 pair for diagnostic power before the decoder scans the data again. Sample diagnostics less often or accumulate them in the existing DSP pass. The driver also copies USB data into a slot before the probe copies it into its DSP queue. Avoid passing a borrowed pointer beyond the callback. Only consider changing ownership if profiling shows copies are limiting throughput.

The integrated adapter must distinguish gain changes from clock resets. Require a fresh successful write identifier, including at zero gain. Discard pending decoder overlap and exclude transitional samples from gain decisions and output. Advance the 12 MHz clock by five ticks per observed pair, **including excluded samples**, only while continuity holds. Preserve the Beast connection only on that path. Apply TIME-03 on actual or unknown loss. Test this with timestamped frames before enabling network output.

### Reproduction and rollback

Use ESP-IDF 5.5.4 and a clean `esp_rtl_sdr` component at `f24844cf579fab1b74137edc80901f1c502cc478`. Apply `experiments/live-gain/v099.patch` from the component root with `git apply`. It already includes the alternate PID, sequence and counter changes. Do not stack `rtl2832.patch` on top. From `experiments/live-gain`, use fresh build and configuration paths for each variant:

```sh
export IDF_TARGET=esp32p4 IDF_COMPONENT_MANAGER=0
idf.py -B build-counter -D SDKCONFIG="$PWD/config-counter" -D EXTRA_COMPONENT_DIRS="$COMPONENTS" build
idf.py -B build-rf -D SDKCONFIG="$PWD/config-rf" -D EXTRA_COMPONENT_DIRS="$COMPONENTS" -D 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.rf' build
```

Set `COMPONENTS` to the absolute parent of `esp_rtl_sdr`. Verify `CONFIG_ADSB_COUNTER_SOAK` is enabled only in the counter build. Capture UART at 115200 baud. Require steps 0–65 and `RX result`. `wait` counts blocks before the new label, not elapsed write time. `ref` and `early` report linear power multiplied by 100. No conclusion is valid after a timeout, a missing window or a nonzero error count.

A temporary C++17 check with undefined-behavior instrumentation exercised the actual gain branch and mailbox with simulated I/O across 393,216 mask, eligibility and failure combinations. It checked control routing and label publication, not physical concurrency. Both builds succeeded. Applying the patch to the clean source reproduced the compiled driver byte-for-byte. A subsequent independent static review of `3839d45..e45ef1d` passed for the standalone bench scope. It did not repeat the hardware tests.

The original 831,952-byte application was backed up and verified before testing. Only the application at `0x110000` was replaced. The original SHA-256 `189c18a916bd7ab24e0fed83f8429af45c0cd009e3428820a8dc450dd17209df` was restored and flash verification passed. The receiver returned to fixed 40.2 dB and channel 36.

## 9. Continuous autogain integration — 2026-12-16

**Bench only. Keep the outdoor deployment on hold.** The USB and clock tests passed. Automatic reception and the high-gain processing target did not pass.

The live path shares a 16 ms software deadline across the repeater sequence and tuner writes. It does not sleep to retry a stall. This is a limit on deliberate waiting, not a scheduling guarantee or proof that six slots are free. Compare registers 0x05, 0x07 and 0x0c against the driver's valid shadow. If any is unknown, program all three in order. A partial failure cannot publish a new gain number. Startup and other controls retain the conservative path.

### Verification

- ESP-IDF 5.5.4 built fixed, shadow, automatic and counter images. Automatic output on port 30004 failed configuration as required. Reapplying both driver patches reproduced the compiled sources byte for byte. Two independent static reviews of `e45ef1d..10912e9` passed for USB control and for the gain adapter, decoder and Beast integration.
- Temporary GCC C11 checks with undefined-behavior instrumentation passed for 2,049 synthetic DF17 records across 2,048 changes, including zero, stale labels, partial guards and exact encoded Beast time. The checks covered 31 known gaps, nine clock breaks, request rejection and timeout. A C++17 check ran 40,368 combinations of ladder endpoints, shadow validity and simulated failures against the live register loop. With a complete shadow, 27 upward adjacent changes need one tuner write and one needs two. All retain the two repeater operations.
- The section 8 counter run repeated with the second patch. All 64 changes completed. Across 10,240 measured blocks, there were no byte mismatches, sample-index or sequence gaps, invalid blocks, errors or drops. Rates before, during and after changes were 2,399,990, 2,399,991 and 2,399,989 pairs/s. Maximum USB completion interval: 3.461 ms. Maximum application callback interval: 9.838 ms versus 16.401 ms in section 8. Marked overlapping blocks fell from 193 to 128. These are two individual runs, not worst-case bounds.

### Combined indoor RF, decoder, channel 36 and isolated Beast TCP

- **Forced steps and fault.** A temporary build held 40.2 dB until the network lease, then alternated 42.1 and 40.2 dB each observation. It completed 64 changes without a clock reset or reconnect. The isolated listener received five complete records with increasing timestamps, including three CRC-valid DF17/18 records. Ten earlier records preceded connection. On request 65, the test substituted a USB error before the changed register write. The probe reported one fault, no confirmed gain and stopped output. The listener saw EOF without a partial record. This exercised the software failure path, not a physical USB stall. Queue high-water estimate: two of six slots. No transfer errors or decoder drops. Reported 256-block gain means were 214–218 µs, **above the 200 µs target**. Peak combined DSP time was 3,825 µs, above one input period.
- **Unmodified automatic policy.** At 75.65 s the board reported 26 requests, 241 excluded blocks, 27 decoder gaps including startup, one USB sequence break at initialization, zero clock resets, no faults, no decoder drops and one TCP connection. The last gain was 3.7 dB. Reported gain means were 129–130 µs. The isolated listener received zero records in 55 s and failed its nonempty-output check. The decoder still reported zero frames at 80.70 s. The idle listener ended its test before the last serial snapshot. Do not infer a gain-related reconnect from subsequent attempts.
- **Rollback.** Before testing, the application matched the 831,952-byte digest in section 8. Only the application at `0x110000` changed. Flash verification passed after restoring that image. RAM provisioning restored fixed 40.2 dB and channel 36. The receiver and readsb showed a TCP connection on port 30004, but fixed gain also produced zero frames in the first 130 s. No simultaneous reference was available. The cause of the low indoor counts is unknown.

Keep the six-block guard. Test both modes with the same known RF input and measure the gain calculation at high signal levels before adopting automatic gain. Recheck port 30004 payload delivery when known traffic is present. A connected socket alone does not prove delivery.
