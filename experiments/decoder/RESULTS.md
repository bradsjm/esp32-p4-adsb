# Decoder spikes, 2026-12-19

The best combined candidate for further validation is `mix`. It recovered all generated timing offsets and all selected single-bit and DF errors. Its median host cost was close to stock. `max` also recovers paired errors and scans for Mode A/C. It costs more and needs a much larger false-positive study. Neither result establishes P4 throughput or better live reception than readsb.

## Current Advanced decoder acceptance criteria

Choose the least costly configuration that delivers a repeatable, useful reception gain under representative traffic. Accept extra processing work when it improves reception and the P4 keeps up. If two configurations deliver comparable results, prefer the one that uses less processing time. With all options off, preserve the original output and investigate costs that buy no benefit.

- **Benefit:** Compare the same samples and gain settings. Report normal frames and DF17/18 broadcasts separately when available. Check extra messages for validity, duplicates and losses of previously valid messages. Count private repair and Mode A/C candidates separately. Do not treat them as delivered messages, unique aircraft or map positions.
- **Capacity:** Compare full worker time, scheduling delays, queue recovery and memory under quiet and busy live traffic. The 3,413.33 µs input interval is a reference for sustained throughput. A temporary spike that the queue absorbs is not a failure. Worker elapsed time includes preemption and is not CPU utilization.
- **Block deployment** for incorrect output, leaked experimental candidates, acquisition or allocation failures, sample loss, USB errors, persistent backlog, memory exhaustion or leaks, unexpected restarts, or unsafe settings and rollback behavior. Investigate loss before retrying. Keep the existing device safety checks.
- **Hold a recommendation** when the benefit does not justify the cost, output quality is uncertain, or live stability has not been demonstrated. A single short replay can justify a live stability test, not a change of defaults or permanent deployment.

The old 1% mean, 100 µs p99 increase and per-pass p99 limits below are historical. No fixed CPU percentage replaces them. Run `python3 -B experiments/decoder/timing.py report` for the P4 comparison. Exit zero means the replay evidence passed validation, not that the firmware passed qualification. Missing or inconsistent evidence and recorded continuity or isolation violations still fail validation. Host timing is diagnostic only.

**Current evidence:** The first complete P4 capture yielded 100 more normal frames with all options enabled at about 349 µs more worker time per block. It showed no acquisition loss. The replay did not establish the validity of every extra frame or sustained stability. Cache, retries and air-to-air replies together (mask 7) added 93 frames for about 132 µs more per block. Air-to-air alone added 86 frames. These replies do not provide map positions. Compare useful broadcast gains before recommending a configuration.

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

**Historical host decision under the previous limits.** Run `python3 -B experiments/decoder/timing.py report --host-only` to read the 4,440 rows in `timing-host.csv`. The measured source is commit `68722bf`, including decoder `de6facb`. The CSV records nanoseconds, seed 412, compiler, flags and hashes. These are host worker estimates without FreeRTOS scheduling or hardware locks. They do not measure the P4. The separate pre-dispatch run in `timing-host-before.csv` used rounded microseconds. Do not pool the runs or use the earlier rows as controls.

Each corpus used 15 forward/reverse pairs of 37 arms on identical input. Each pass timed 320 blocks after eight warmup blocks and a reset. Compare all-off against the original decoder at `5dff91e` within each round. Average the two relative differences in each pair. The bounds below are separate one-sided 95% limits (mean ± 1.761 × sample standard deviation / √15).

| Input | Mean difference (µs) | Mean overhead | Bounds | p99 difference (µs) | Verdict |
|---|---:|---:|---:|---:|---|
| Quiet | +0.18 | 1.20% | 0.78–1.63% | −0.12 | Inconclusive |
| Busy | +1.19 | 4.33% | 3.76–4.90% | +1.67 | Fail |
| Damaged | +2.26 | 6.76% | 6.20–7.31% | +2.28 | Fail |
| Collisions | +1.20 | 5.50% | 5.09–5.90% | +1.40 | Fail |

All four default lower bounds were positive. Under the former rules, a comparison passed only if the upper bounds are at most 1% for mean overhead and 100 µs for p99. A lower bound above either limit fails. Other crossings are inconclusive. The largest gated p99 difference upper bound was 5.255 µs, rounded up. The highest worker p99 was 95.835 µs, below 3,413.33 µs. Feature costs are separate. With mask 255, mean costs relative to the original were +7.01%, +41.95%, +80.41% and +23.87%, respectively.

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

## Fixed-zero diagnostic (host only)

**No variant met the 1% mean limit.** The fixed-zero slowdown reproduced without runtime selection or accounting. The historical decoder is R. A uses the current fixed-zero control. B combines ordinary slicing and validation in one function. C removes the weak threshold parameter. D combines B and C.

On this AArch64 build, GCC 14.2.0 at `-O2` produced identical preamble instructions for all four variants. It had already folded the 75% threshold and removed the ordinary header-repair check. A and C call separate slicing and parity functions; their candidate branches differ. B and D call a combined `attempt` function. Their normalized code and relocations matched, so D uses B's measurements. The D versus B difference is zero by construction, not an independent estimate. D versus A equals B versus A. D versus C shows the boundary change with the strict source form.

B reduced busy worker time against A by 0.327 µs (1.113%), but remained 2.143% above R. C reduced collision worker time against A by 0.177 µs (0.781%). Identical preamble instructions rule out attributing that difference to threshold arithmetic alone. Neither change explains the remaining gap. Code layout, other decoder differences and the historical callback path are not isolated. All comparisons are exploratory. The largest worker p99 was 50.084 µs. All worker p99 increases against R had upper bounds below 3 µs. Keep production unchanged. Any later candidate needs fresh 37-arm qualification before P4 testing.

Run `python3 -B experiments/decoder/isolate.py report` to read `isolate-host.csv` without timing. Build `2e1981585d5e` has 480 rows: four retained arms × four corpora × 15 rotated forward/reverse pairs. Each pass used eight warmup blocks, a reset and 320 measured blocks. The p99 is the 317th smallest duration. Each comparison uses the right arm minus the left, or 100 × (right / left − 1). Average the two changes within each pair. Brackets give separate one-sided 95% bounds using 1.761 × sample standard deviation / √15. These estimates exclude FreeRTOS scheduling and hardware locks.

<details><summary>Diagnostic differences by corpus and timer</summary>

| Input | Arms | Timer | Mean (µs) | Mean (%) | p99 (µs) |
|---|---|---|---:|---:|---:|
| quiet | RA | decode | +0.230 [0.156,0.304] | +1.756 [1.201,2.312] | +0.651 [-0.106,1.408] |
| quiet | RA | worker | +0.275 [0.186,0.364] | +1.863 [1.270,2.457] | +0.761 [0.047,1.475] |
| quiet | RB | decode | +0.216 [0.143,0.288] | +1.652 [1.104,2.201] | +0.043 [-0.371,0.457] |
| quiet | RB | worker | +0.240 [0.158,0.323] | +1.634 [1.078,2.189] | +0.007 [-0.495,0.509] |
| quiet | RC | decode | +0.300 [0.258,0.343] | +2.287 [1.951,2.622] | +0.924 [0.345,1.502] |
| quiet | RC | worker | +0.346 [0.296,0.395] | +2.336 [1.994,2.678] | +1.007 [0.448,1.566] |
| quiet | AB | decode | -0.014 [-0.068,0.039] | -0.094 [-0.496,0.308] | -0.608 [-1.378,0.162] |
| quiet | AB | worker | -0.035 [-0.097,0.028] | -0.216 [-0.632,0.200] | -0.754 [-1.529,0.021] |
| quiet | AC | decode | +0.070 [0.003,0.138] | +0.535 [0.029,1.041] | +0.272 [-0.260,0.804] |
| quiet | AC | worker | +0.071 [-0.009,0.150] | +0.479 [-0.050,1.007] | +0.246 [-0.289,0.780] |
| quiet | CD | decode | -0.085 [-0.155,-0.014] | -0.611 [-1.127,-0.095] | -0.881 [-1.505,-0.256] |
| quiet | CD | worker | -0.105 [-0.186,-0.025] | -0.678 [-1.202,-0.154] | -1.000 [-1.593,-0.407] |
| busy | RA | decode | +0.881 [0.630,1.132] | +3.456 [2.460,4.451] | +1.219 [0.102,2.337] |
| busy | RA | worker | +0.906 [0.639,1.173] | +3.329 [2.338,4.320] | +1.258 [0.113,2.403] |
| busy | RB | decode | +0.566 [0.320,0.812] | +2.237 [1.266,3.208] | +0.871 [-0.348,2.089] |
| busy | RB | worker | +0.579 [0.320,0.838] | +2.143 [1.186,3.099] | +0.821 [-0.431,2.072] |
| busy | RC | decode | +0.841 [0.612,1.069] | +3.284 [2.385,4.183] | +1.213 [0.579,1.846] |
| busy | RC | worker | +0.870 [0.645,1.096] | +3.184 [2.352,4.015] | +1.200 [0.556,1.844] |
| busy | AB | decode | -0.315 [-0.527,-0.104] | -1.143 [-1.946,-0.340] | -0.349 [-1.238,0.540] |
| busy | AB | worker | -0.327 [-0.547,-0.108] | -1.113 [-1.894,-0.331] | -0.438 [-1.333,0.458] |
| busy | AC | decode | -0.041 [-0.300,0.219] | -0.101 [-1.083,0.880] | -0.007 [-1.041,1.028] |
| busy | AC | worker | -0.036 [-0.301,0.229] | -0.075 [-1.015,0.865] | -0.058 [-1.048,0.932] |
| busy | CD | decode | -0.275 [-0.448,-0.101] | -1.010 [-1.658,-0.361] | -0.342 [-1.375,0.692] |
| busy | CD | worker | -0.291 [-0.468,-0.115] | -1.008 [-1.625,-0.391] | -0.379 [-1.413,0.654] |
| damaged | RA | decode | +1.514 [1.290,1.738] | +4.938 [4.183,5.693] | +1.681 [1.104,2.257] |
| damaged | RA | worker | +1.521 [1.294,1.748] | +4.694 [3.974,5.415] | +1.729 [1.092,2.367] |
| damaged | RB | decode | +1.302 [1.022,1.583] | +4.257 [3.325,5.190] | +1.814 [1.023,2.605] |
| damaged | RB | worker | +1.315 [1.030,1.600] | +4.067 [3.172,4.962] | +1.740 [0.952,2.529] |
| damaged | RC | decode | +1.574 [1.348,1.801] | +5.126 [4.370,5.881] | +2.183 [1.520,2.846] |
| damaged | RC | worker | +1.585 [1.360,1.810] | +4.883 [4.174,5.592] | +2.171 [1.467,2.875] |
| damaged | AB | decode | -0.211 [-0.437,0.014] | -0.628 [-1.327,0.071] | +0.133 [-0.534,0.801] |
| damaged | AB | worker | -0.206 [-0.436,0.025] | -0.580 [-1.257,0.098] | +0.011 [-0.732,0.754] |
| damaged | AC | decode | +0.061 [-0.207,0.328] | +0.229 [-0.605,1.064] | +0.503 [-0.225,1.230] |
| damaged | AC | worker | +0.064 [-0.207,0.335] | +0.227 [-0.572,1.026] | +0.442 [-0.375,1.258] |
| damaged | CD | decode | -0.272 [-0.521,-0.023] | -0.807 [-1.576,-0.039] | -0.369 [-1.192,0.453] |
| damaged | CD | worker | -0.270 [-0.521,-0.019] | -0.762 [-1.496,-0.028] | -0.431 [-1.257,0.395] |
| collisions | RA | decode | +0.809 [0.723,0.894] | +4.110 [3.668,4.553] | +1.207 [0.160,2.254] |
| collisions | RA | worker | +0.838 [0.737,0.939] | +3.919 [3.439,4.399] | +1.374 [0.295,2.452] |
| collisions | RB | decode | +0.734 [0.599,0.869] | +3.732 [3.043,4.421] | +0.969 [-0.096,2.035] |
| collisions | RB | worker | +0.751 [0.604,0.898] | +3.514 [2.824,4.205] | +1.056 [-0.045,2.157] |
| collisions | RC | decode | +0.649 [0.511,0.786] | +3.299 [2.601,3.998] | +0.521 [-0.263,1.305] |
| collisions | RC | worker | +0.662 [0.516,0.808] | +3.094 [2.411,3.778] | +0.618 [-0.115,1.352] |
| collisions | AB | decode | -0.075 [-0.183,0.034] | -0.348 [-0.877,0.181] | -0.237 [-1.005,0.530] |
| collisions | AB | worker | -0.087 [-0.201,0.026] | -0.375 [-0.884,0.134] | -0.318 [-1.061,0.425] |
| collisions | AC | decode | -0.160 [-0.285,-0.036] | -0.767 [-1.370,-0.164] | -0.686 [-1.666,0.294] |
| collisions | AC | worker | -0.177 [-0.312,-0.042] | -0.781 [-1.383,-0.178] | -0.755 [-1.775,0.264] |
| collisions | CD | decode | +0.085 [-0.037,0.207] | +0.437 [-0.154,1.029] | +0.449 [-0.442,1.339] |
| collisions | CD | worker | +0.090 [-0.043,0.222] | +0.424 [-0.170,1.019] | +0.437 [-0.501,1.376] |

</details>

<details><summary>Prior 37-arm run: component mean changes (%) and bounds</summary>

These are separate estimates from `timing-host.csv`, build `ecbec68c29b8`, not pooled controls. Arm 0 is historical. Arms 1/2/3 are fixed, runtime and final for mask 0. Arms 25/26/27 are the corresponding controls for mask 128. Decoder time excludes selection and publication, so differences in that column do not directly measure the cost of those operations.

| Input | Arms | Decoder | Worker |
|---|---|---:|---:|
| quiet | 0→1 | 1.38 [0.81, 1.94] | 1.51 [0.93, 2.09] |
| quiet | 1→2 | 0.54 [0.12, 0.96] | 0.18 [-0.23, 0.58] |
| quiet | 2→3 | -0.69 [-1.08, -0.31] | -0.45 [-0.82, -0.08] |
| quiet | 0→3 | 1.19 [0.76, 1.63] | 1.2 [0.78, 1.63] |
| quiet | 25→26 | 10.17 [9.85, 10.48] | 8.67 [8.39, 8.95] |
| quiet | 26→27 | -0.43 [-0.8, -0.06] | -0.15 [-0.52, 0.23] |
| busy | 0→1 | 3.35 [2.97, 3.72] | 3.27 [2.91, 3.63] |
| busy | 1→2 | 0.51 [0.13, 0.88] | 0.44 [0.07, 0.81] |
| busy | 2→3 | 0.62 [0.34, 0.9] | 0.59 [0.32, 0.87] |
| busy | 0→3 | 4.5 [3.92, 5.08] | 4.33 [3.76, 4.9] |
| busy | 25→26 | 4.23 [3.9, 4.56] | 3.96 [3.63, 4.28] |
| busy | 26→27 | 0.73 [0.43, 1.04] | 0.76 [0.44, 1.07] |
| damaged | 0→1 | 3.89 [3.38, 4.41] | 3.69 [3.18, 4.2] |
| damaged | 1→2 | 1.91 [1.28, 2.53] | 1.79 [1.17, 2.42] |
| damaged | 2→3 | 1.2 [0.64, 1.77] | 1.17 [0.63, 1.72] |
| damaged | 0→3 | 7.12 [6.54, 7.69] | 6.76 [6.2, 7.31] |
| damaged | 25→26 | 5.23 [4.53, 5.94] | 5.0 [4.31, 5.69] |
| damaged | 26→27 | 2.57 [1.59, 3.55] | 2.48 [1.51, 3.44] |
| collisions | 0→1 | 3.7 [3.44, 3.95] | 3.59 [3.35, 3.83] |
| collisions | 1→2 | 1.53 [1.13, 1.92] | 1.32 [0.93, 1.72] |
| collisions | 2→3 | 0.49 [0.09, 0.89] | 0.51 [0.12, 0.91] |
| collisions | 0→3 | 5.79 [5.37, 6.2] | 5.5 [5.09, 5.9] |
| collisions | 25→26 | 7.07 [6.41, 7.73] | 6.55 [5.93, 7.16] |
| collisions | 26→27 | 1.11 [0.55, 1.67] | 1.14 [0.6, 1.68] |

</details>

## Advanced decoder: physical P4 benchmark

The host performance gate failed. The user authorized a separate hardware benchmark with the original overhead limits. The host checks for output equivalence, schedule, sanitizer errors and event coverage remained mandatory. The physical runs do not change the host result.

The isolated trial image was `0.15.0-timing` (binary SHA-256 `f6d80417842f27f7121e203dc27fbcccc391452de0fffd9cc0daf8e3b6d4a220`). Its linked code has no confirmation or frame submission function. Each boot uses 400 MHz, 2.4 MS/s, fixed 36.4 dB gain and shadow measurements. The worker skips 1,024 live transfers and captures 320 contiguous blocks (5 MiB). One live transfer paces each replay block. Each of 37 arms runs on those same bytes in both directions, starting at capture CRC32 modulo 37. Eight warmup blocks precede a reset and 320 measured blocks. Including capture and warmup, the 25,616 transfers take about 87.44 seconds. Automatic rollback starts at 180 seconds.

The worker clock includes selection, decoder, callback checksum, shadow work, publication and preemption. It excludes setup, drain, row export and summary calculations. Decoder-only time excludes selection, shadow work and publication. This is concurrent capture and replay, not live end-to-end forwarding. Each pass checks shadow completions at blocks 147 and 293 and timing publication at 256. Final arms also check the option minute rollover at 160. The event times are full worker times for those blocks, not incremental costs. A pass p99 is the 317th smallest duration of 320.

**First attempt: incomplete.** The trial started in ota_0 (boot 459272107) after a single upload from confirmed boot 2095196417. The collector received a response without `boot_id` before it collected a complete pair of rounds. It rejected the attempt. No timing rows were accepted. The original firmware returns reduced diagnostics for `/api/info?first=0` without `boot_id`, but full diagnostics for `/api/info`. The missing field is consistent with a firmware transition. The response alone does not explain why the trial ended early. The historical crash record names a different ELF.

The client verified automatic rollback to confirmed 0.15.0 in ota_1 (boot 730479758). The original ELF digest matched, streaming and automatic gain resumed, and both forwarding settings were off. The series stopped without a second upload. P4 overhead and continuity remain unverified.

**Diagnostic follow-up.** Read-only requests on the restored receiver at uptime 120 s reproduced the response difference: `/api/info?first=0` omitted the boot ID and `/api/info` identified boot 730479758. `firmware/main/diagnostics.c` returns before adding boot identity unless the path exactly matches `/api/info`. The trial image handles the cursor separately. The two commits immediately before upload and after rollback (`2c885a5` and `7518771`) are 99 seconds apart, less than the 180-second expiry. In `firmware/main/boot_policy.c`, the trial supervisor can also roll back on fatal health status. Unlike a normal restart, that branch does not retain the reason. The first attempt did not save enough evidence to identify a failing service.

On subsequent failures, `timing.py` saves the sequence of observed boot identities, health, memory, acquisition and decoder progress in `.qualification/timing/failed.jsonl` after monitoring rollback. If the cursor response lacks a boot ID, the collector requests plain `/api/info` for identification only. It never accepts measurements from that response. A polling gap can still hide the final health transition. In a host simulation of `health_step` at 250 ms intervals, five isolated stalls went from healthy to fatal in one tick: pending buffer returns (5 s), sender progress (10 s), and USB owner, network or HTTP progress (30 s). Sample and decoder stalls produced advance warnings. These are possible failure paths, not observations of the failed trial.

**Second attempt: acquisition could not start.** One authorized diagnostic upload used the rebuilt image (binary SHA-256 `edbe6514aa35a511f1a68d2fcd01decc5273dab8ae6afe9b5c64234ad793d47c`, ELF `6bb0156f489c172f7eaf076a0fb0ab6b196f3191565e771fc2ebb9716d791855`). All 24 trial snapshots from uptime 5–33 s on boot 4049144534 reported degraded acquisition, zero streams and zero decoder blocks. The decoder was available. After the first snapshot, all 23 remaining snapshots reported receiver error 257 (0x101, ESP_ERR_NO_MEM). These are polls of a retained error, not 23 separate allocation failures. The receiver alternated between starting and retrying. The return to the original image is consistent with the 30-second acquisition health deadline. No pass completed, so this attempt says nothing about decoder speed.

The last trial snapshot showed 110,311 bytes of free internal memory, a largest internal block of 31,744 bytes and 27,777,228 bytes of free PSRAM. The driver requests four 16,384-byte USB buffers separately. Neither the availability of suitable DMA memory at allocation time nor the failing allocation site is known. Both acquisition setup and stream startup can propagate allocation failures. The trial ELF contains 14 internal copies each of `lookup` (1,024 bytes) and `single` (448 bytes). Sharing one immutable pair would reclaim 19,136 bytes in the benchmark. This is a candidate mitigation, not a verified fix.

Automatic rollback restored confirmed 0.15.0 in ota_1 (boot 3559129494), normal streaming and automatic gain. Active and saved forwarding remained disabled. The client rejected the incomplete run, saved the diagnostic trace locally (`.qualification/timing-730479758/failed.jsonl`, SHA-256 `b0f424992165ef5b33dca63192819557bc325a5aff2360e74cf46d7881cd8eab`) and stopped without a second upload.

**Third attempt: shared repair tables.** The benchmark generator now gives all 13 controls read access to the final decoder's repair tables. One startup call initializes both tables before timed work. The new ELF has one 1,024-byte lookup table and one 448-byte syndrome table instead of 14 pairs. This saves 19,136 bytes of static internal RAM. The production firmware and its acquisition settings did not change. All 37 arms matched the earlier host output checksums, counts and publication checks in two optimized rounds per corpus. The sanitizer checks and separate fixed-zero diagnostic also passed on all four corpora. These are correctness checks, not new host timing estimates.

The reviewed image has binary SHA-256 `cd50158e2636c30831df5c3ef7d1599ce6bbe54c6f4fb6e3bb2ed6e2a91b20f8` and ELF SHA-256 `7fc09907999e5d5642edf42138baabd0d8ebd2fa425e749e9ec6da215c65878b`.

**First complete P4 capture.** Boot 647608486, CRC32 3906814883, offset 16. The radio started. All 74 passes completed on the same 320 blocks. The client verified output and event consistency and saved 23,680 timed calls in aggregate form in `timing-p4.csv`. No USB errors, gaps, drops, feed attempts or sends were observed. Queue peak was three blocks. Minimum reported worker stack headroom was 5,248 bytes. Automatic rollback restored confirmed 0.15.0 in ota_1 on boot 2830266379. Streaming and automatic gain resumed. Live and saved forwarding were disabled.

| Decoder | Mean decoder µs | Mean worker µs | Forward / reverse worker p99 µs | Late calls / 640 | Normal frames / pass | Private candidates / pass |
|---|---:|---:|---:|---:|---:|---:|
| Original | 1,343.27 | 1,556.22 | 2,612 / 4,011 | 9 | 346 | 0 |
| Final, all off | 1,405.20 | 1,621.46 | 3,062 / 3,146 | 5 | 346 | 0 |
| Final, all on | 1,690.46 | 1,905.36 | 3,821 / 4,754 | 14 | 446 | 229 |

**Worker timing variation.** Of 74 passes, 30 had p99 above 3,413.33 µs. In total 259 calls exceeded the interval. The longest took 7,885 µs. Full worker times for shadow blocks 147 and 293 ranged from 1,643–2,313 and 1,504–2,314 µs respectively. Minute rollover at 160 ranged from 1,578–4,735 µs on final arms. Publication at 256 ranged from 1,471–4,916 µs. Preemption is included; the data cannot attribute a spike to the event itself.

The mean of the two paired worker changes versus original was +4.20% with all options off and +22.44% with all on. The latter includes algorithm work. Compared with the corresponding fixed controls, selection plus accounting measured +1.64% and +1.27% respectively. These are estimates from one capture, not independent replications. One capture cannot provide bounds across independent captures. The two earlier attempts produced no timing data. Do not combine different binaries or infer a release verdict from one capture.
