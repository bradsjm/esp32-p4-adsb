# Decoder spikes, 2026-12-19

The best combined candidate for further validation is `mix`. It recovered all generated timing offsets and all selected single-bit and DF errors. Its median host cost was close to stock. `max` also recovers paired errors and scans for Mode A/C. It costs more and needs a much larger false-positive study. Neither result establishes P4 throughput or better live reception than readsb.

## Reproduce the measurement

Run `python3 experiments/decoder/run.py readsb p4` from the repository root. The optional `readsb` argument uses the local Ultrafeeder image without network access. The optional `p4` argument compiles decoder objects with ESP-IDF v5.5.4, not a flashable application. Without arguments, the script needs Python 3, a C compiler and `patch`. The variants use a temporary copy of `firmware/main/modes.c` at `fa3afb8`. The experiment does not modify firmware or transmit frames.

For the repeat runs, set `SEED` to each integer from 412 to 416. For the padding check, keep seed 412 and set `PAD_PAIRS` to 0, 16384, 32768 or 49152. The `p4` option also prints compiler stack estimates.

The reference binary was readsb 3.16.22 `5a43f40`, not the newer source revision in the review. Ultrafeeder image ID: `sha256:c16ede61ac8cc61e6f478d7e8bd22b3b5bc94f255cc776ae4e250589076cb28d`. Check the reported version because the local tag can move. All reference file runs ended with abnormal exit 1 at EOF, also observed in `docs/SPIKE-RESULTS.md`. Treat the raw bytes as observed output, not evidence of a complete run, decoder-only loss or a timing baseline.

## Method

Seed 412 generates 1,429 transmission slots, 512 complex samples apart, at 2.4 MS/s. The generator integrates rectangular pulses at five Mode S phases or 25 Mode A/C phases. Both components have bounded, independent synthetic noise. This is a dense stress input, not an RF recording. It has no overlapping transmitters, oscillator drift, multipath or real tuner behavior. The timing test deliberately shifts data by one sample relative to its preamble. It is not a claim about the frequency of this impairment in service.

The oracle compares the multiset of emitted bytes with the original frames before damage. It counts surplus outputs separately. It does not prove trace order, timestamp accuracy, or identity of repeated identical replies. A hit on an unknown-address repair is a real byte match even though our policy intentionally declines it. All prototypes retained 100/100 clean DF17, 100/100 clean DF18 and 100/100 existing DF4/5/11/20/21 frames. Checking valid DF21 before changing its header fixed an early 0/20 regression to 20/20.

Host times are median process CPU nanoseconds per complex pair across seven batches. Each batch processes at least two million pairs. They include state reset, conversion, demodulation and a counting sink, not printing, table setup, USB, Wi-Fi or tracking. The idle column uses a noise-only suffix. The host was AArch64 GCC 14.2 `-O2`. Size columns are bytes from `riscv32-esp-elf-size` on unlinked P4 objects (`ilp32f`, GCC 14.2, `-O2`). Text includes constants. BSS excludes caller-owned state, stack and any link-time changes. Do not convert these host times to P4 cycles.

| Variant | Capability on seed 412 | Busy ns | Idle ns | P4 text | BSS |
|---|---|---:|---:|---:|---:|
| stock | 1/64 colliding replies, 26/100 weak, 0/100 shifted | 3.064 | 1.641 | 2950 | 0 |
| gate | Common baseline: reject unsupported formats after five bits | 2.926 | 1.730 | 2998 | 0 |
| cache | Four probes, full key, oldest replacement: 64/64 colliding DF4 | 2.899 | 1.656 | 3170 | 0 |
| air | Known-address DF0 and DF16: 100/100 each | 3.100 | 1.750 | 3104 | 0 |
| 75 | 26 weak, 0 shifted, 3,088 slices | 2.893 | 1.630 | 3058 | 12 |
| 65 | 28 weak, 11 shifted, 3,797 slices | 2.951 | 1.583 | 3056 | 12 |
| 55 | 28 weak, 11 shifted, 5,056 slices | 2.896 | 1.602 | 3064 | 12 |
| wide | Try remaining phases after failure: 60/100 shifted | 3.124 | 1.590 | 3026 | 0 |
| offset | Try ±3 ticks after normal attempts: 100/100 shifted | 3.218 | 1.646 | 3016 | 0 |
| one | Known address, packed syndrome table: 100/100 singles, 39 weak | 2.853 | 1.591 | 3298 | 1024 |
| header | Check normal parity first, then DF17: 100/100 across five DF bits | 2.923 | 1.574 | 3224 | 0 |
| ac | Framing, quiet bins, slot amplitudes: 100/100 squawk 1234 | 3.310 | 1.670 | 3350 | 0 |
| two | Bounded pair search: 100/100 selected doubles, 41 weak | 2.788 | 1.595 | 3444 | 1472 |
| fast | Four-bit CRC table and frame-level bounds | 2.799 | 1.606 | 3096 | 0 |
| ties | Fast + one, resolve ties as zero before validation: 39 weak | 2.668 | 1.604 | 3436 | 1024 |
| mix | Cache, air, offset, ties, header: 39 weak | 2.989 | 1.595 | 4172 | 1024 |
| max | Mix + two + ac: 42 weak | 3.336 | 1.700 | 4662 | 1472 |

With `-fstack-usage`, the P4 compiler reported 32 bytes for `modes_feed` and 128 for `scan` in all three main builds. The `slice` frame grew from 32 bytes to 48 for both `mix` and `max`. This is not a task stack high-water measurement.

Both combinations keep the 75% detector. At 55%, slice attempts rose 64% over 75% without improving on 65% recovery. No variant emitted surplus bytes, repaired the 100 unknown-address errors or accepted the 100 selected triple errors. This does not establish a false-positive rate. The cache still evicts entries under clustered load. The two-error path can do up to 82 extra lookups per failed eligible candidate. Mode A/C only reaches the benchmark sink, not a Beast encoder. It uses a fixed signal gate and one code in this corpus.

## Reference and repeatability

Seed 412, with `--modeac` enabled. Counts show exact matches out of 100 except the 64 cache cases. Both correction modes recovered all 100 single and 100 header errors. `--no-fix` recovered none of either.

| readsb | Collision | DF0 / DF16 | Weak | Shifted | Double | Unknown | Extra |
|---|---:|---:|---:|---:|---:|---:|---:|
| no-fix | 61 | 99 / 99 | 24 | 51 | 0 | 0 | 6 |
| fix | 59 | 99 / 99 | 44 | 63 | 0 | 100 | 5 |
| aggressive | 58 | 99 / 99 | 52 | 71 | 100 | 100 | 5 |

Only the leading silence changed: 0, 32,768, 65,536 or 98,304 bytes at center. The readsb `--fix` raw Mode A/C counts were 0, 60, 78 and 0. `max` returned 100 each time. Do not rank Mode A/C sensitivity from this comparison.

A separate repeat with seeds 412–416 gave 121/500 weak frames for stock, 176 for `mix`, 213 for `max` and 202 for readsb `--fix`. Shifted counts were 0, 500, 500 and 322. Median busy host times across the five runs were 3.082, 3.094 and 3.396 ns/pair for stock, `mix` and `max`. Small differences are not evidence of a speedup. The repeats share the same pulse model and use different noise, not independent RF captures.

A temporary AddressSanitizer and UndefinedBehaviorSanitizer run checked `max`. It recovered the DF17 seed, all 83 eligible single-bit positions and all 3,403 eligible pairs in order, with no extras. It also exercised input lengths 153, 154, 288, 289, 290, 512, 8191, 8192 and 8193 pairs. This checks the chosen synthetic sequence, not every address, corruption or cache state.

## Live P4 trial

On December 19, 2026, the P4 ran all 17 configurations twice at 400 MHz and 36.4 dB. See [trial design](TRIAL.md) and [raw observations](p4.csv). Each pass used the same 3.495 seconds of received I/Q. This capture has no independent truth labels and stayed on the device. Only the synthetic runs above compare with readsb.

Mean is the combined elapsed time per 8,192-pair block in microseconds. P99 is the larger of the two per-pass upper bounds. Late is the number of calls above 3,413 µs out of 2,048. Counts are per pass. Each pair matched in all four counts and the ordered checksum.

| Variant | All | DF17/18 | DF0/16 | A/C | Mean µs | P99 µs | Late |
|---|---:|---:|---:|---:|---:|---:|---:|
| stock | 933 | 547 | 0 | 0 | 1361.8 | 2400 | 5 |
| gate | 933 | 547 | 0 | 0 | 1361.4 | 2500 | 2 |
| cache | 937 | 547 | 0 | 0 | 1323.5 | 2100 | 2 |
| air | 1315 | 547 | 382 | 0 | 1347.8 | 2300 | 5 |
| 75 | 933 | 547 | 0 | 0 | 1350.9 | 2300 | 3 |
| 65 | 948 | 556 | 0 | 0 | 1406.2 | 2600 | 6 |
| 55 | 952 | 557 | 0 | 0 | 1531.4 | 2700 | 11 |
| wide | 947 | 550 | 0 | 0 | 1368.9 | 2000 | 2 |
| one | 992 | 606 | 0 | 0 | 1350.5 | 2300 | 2 |
| header | 949 | 553 | 0 | 0 | 1385.4 | 2400 | 7 |
| ac | 2411 | 547 | 0 | 1478 | 1564.2 | 2500 | 5 |
| two | 1014 | 628 | 0 | 0 | 1337.0 | 2200 | 2 |
| fast | 933 | 547 | 0 | 0 | 1334.2 | 2400 | 4 |
| ties | 994 | 606 | 0 | 0 | 1358.2 | 2400 | 5 |
| offset | 943 | 547 | 0 | 0 | 1365.4 | 2400 | 4 |
| mix | 1422 | 617 | 403 | 0 | 1411.6 | 2500 | 7 |
| max | 2924 | 641 | 403 | 1478 | 1598.2 | 2700 | 5 |

The queue peaked at three blocks. The receiver reported no USB errors, gaps or decoder drops. Of 34,816 measured calls, 77 exceeded one block interval. The longest took 6,047 µs. Queue buffering matters even when average cost is low. These are decoder wall times, not utilization of the complete receiver.

- Prioritize single-bit repair for validation. It added 59 DF17/18 candidates over stock with a similar mean. Two-bit repair added another 22, but this recording cannot rule out false corrections.
- Prefer the 75% gate to 55% for now. Moving from 65% to 55% added one DF17/18 candidate and 125 µs per block.
- Keep Mode A/C separate. It added 1,478 unverified legacy candidates, no DF17/18 gain and about 202 µs per block versus stock.
- The combined `mix` variant added 70 DF17/18 candidates (+12.8%) at 49.8 µs more per block (+3.7%). The 403 DF0/16 replies are not ADS-B broadcasts. Confirm the additional frames with longer labeled captures before considering production use.

The trial ran unconfirmed in ota_0. Automatic rollback restored confirmed 0.15.0 in ota_1 with the original ELF SHA-256 `a2506d010c7d1c8b03895c513f0defb0df7a385f5b198dcfce2e1ce260a20f87`. The receiver resumed streaming. Live and saved Beast forwarding remained disabled. Trial connection attempts and sent records were both zero. The inactive slot now contains the rejected trial. The device reports no previous valid image for manual rollback.

## Advanced decoder dispatch: host qualification

**Blocked before OTA.** Run `python3 -B experiments/decoder/timing.py report --host-only` to read the 4,440 rows in `timing-host.csv`. Exit 1 means the timing gate did not pass. The measured source is commit `68722bf`, including decoder `de6facb`. The CSV records nanoseconds, seed 412, compiler, flags and hashes. These are host worker estimates without FreeRTOS scheduling or hardware locks. They do not measure the P4. The separate pre-dispatch run in `timing-host-before.csv` used rounded microseconds. Do not pool the runs or use the earlier rows as controls.

Each corpus used 15 forward/reverse pairs of 37 arms on identical input. Each pass timed 320 blocks after eight warmup blocks and a reset. Compare all-off against the original decoder at `5dff91e` within each round. Average the two relative differences in each pair. The bounds below are separate one-sided 95% limits (mean ± 1.761 × sample standard deviation / √15).

| Input | Mean difference (µs) | Mean overhead | Bounds | p99 difference (µs) | Verdict |
|---|---:|---:|---:|---:|---|
| Quiet | +0.18 | 1.20% | 0.78–1.63% | −0.12 | Inconclusive |
| Busy | +1.19 | 4.33% | 3.76–4.90% | +1.67 | Fail |
| Damaged | +2.26 | 6.76% | 6.20–7.31% | +2.28 | Fail |
| Collisions | +1.20 | 5.50% | 5.09–5.90% | +1.40 | Fail |

All four default lower bounds were positive. A comparison passes only if the upper bounds are at most 1% for mean overhead and 100 µs for p99. A lower bound above either limit fails. Other crossings are inconclusive. The largest gated p99 difference upper bound was 5.255 µs, rounded up. The highest worker p99 was 95.835 µs, below 3,413.33 µs. Feature costs are separate. With mask 255, mean costs relative to the original were +7.01%, +41.95%, +80.41% and +23.87%, respectively.

Selection compares runtime with fixed masks without accounting. Accounting compares final with runtime. Combined compares final with fixed. The table lists decimal masks that did not pass.

| Input | Comparison | Failed | Inconclusive |
|---|---|---|---|
| quiet | default | — | 0 |
| quiet | selection | 128 | 1, 2, 4, 8, 7 |
| quiet | combined | 128, 255 | 2, 4, 8, 7 |
| quiet | accounting | 255 | 4 |
| busy | default | 0 | — |
| busy | combined | 1, 4, 8, 128, 7, 55 | 0, 2, 16, 80, 255 |
| busy | selection | 1, 4, 128, 7, 55 | 2, 8, 16 |
| busy | accounting | — | 8, 80, 128 |
| damaged | default | 0 | — |
| damaged | selection | 0, 1, 2, 4, 8, 16, 128, 7, 55 | 80, 255 |
| damaged | accounting | 128 | 0 |
| damaged | combined | 0, 1, 2, 4, 8, 16, 128, 7, 55 | 255 |
| collisions | default | 0 | — |
| collisions | selection | 1, 4, 128, 7, 55 | 0, 2, 8, 255 |
| collisions | combined | 0, 1, 4, 128, 7, 55 | 8, 255 |
| collisions | accounting | — | 128 |

All 192 legal masks matched `792346d` on three differential seeds. Both host and P4 builds had two stock and eight enabled candidate call sites. Against `792346d`, P4 decoder object text increased from 7,752 to 15,220 bytes. Static RAM remained 1,472 bytes. Compiler stack estimates for `modes_feed` fell from 112 to 96 bytes. The former 112-byte candidate frame became 64 bytes for stock and 128 bytes for enabled options. These are per-function estimates, not task stack measurements. The production prototype occupied 0x11f0d0 bytes of a 0x600000-byte slot. No isolated timing image was qualified or uploaded.
