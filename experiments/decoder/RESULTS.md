# Decoder spikes, 2026-12-19

The first candidate for a P4 run is `mix`. It recovered all generated timing offsets and all selected single-bit and DF errors. Its median host cost was close to stock. `max` also recovers paired errors and scans for Mode A/C. It costs more and needs a much larger false-positive study. Neither result establishes P4 throughput or better live reception than readsb.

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

## Remaining hardware decision

No P4 serial device or recorded I/Q was available. The next experiment needs a bench P4 and representative recordings. Compare stock, `mix` and `max` on identical 16 KiB blocks. At 400 MHz, 8,192 pairs arrive in 3.413 ms (about 1.365 million cycles). Measure worker cycles, high-percentile latency, stack margin, queue growth and lost samples with gain measurement and feed activity enabled. Reject changes that lose continuity, create false aircraft or regress existing formats. Keep synthetic output isolated from the live feed.
