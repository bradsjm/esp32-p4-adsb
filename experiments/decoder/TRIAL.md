# P4 decoder trial

This image is for an isolated, time-limited benchmark. It cannot confirm itself. It does not send decoded frames. It does not change the production source or the saved gain.

## Build boundary

Use the existing qualified firmware dependencies, SDK configuration and built UI from the same checkout. `python3 -B experiments/decoder/trial.py` generates `.qualification/bench` and refuses to overwrite an existing tree. Build this directory as `/project` with the same mounts as `tools/build.sh` for `/components/autogain` and `/ui`. Use ESP-IDF v5.5.4 and `IDF_TARGET=esp32p4`. The generated directory contains a private copy of the firmware configuration. Do not distribute the directory or commit generated artifacts.

Do not use `tools/ota.sh` for this trial. That script attempts to confirm firmware. The application requires a known working rollback slot and a saved station connection. The normal trial supervisor rolls back at 180 seconds or earlier on a fatal condition. Firmware changes on a live receiver require explicit authorization.

## Measurement

The trial holds the saved tuner gain constant. It skips 1,024 USB blocks, then stores the next 1,024 contiguous blocks in PSRAM. At 2.4 MS/s, this is 16 MiB or 3.495 seconds of input. Raw I/Q stays on the device. A capture allocation failure reports `bench_count=-1`. A discontinuity during capture or replay reports `-2`.

Each subsequent live USB block paces one replay call. This tests the worker and queue under concurrent acquisition, not simultaneous live decoding. The worker still measures gain on the incoming block. Replay callbacks count frames instead of forwarding them or updating gain statistics. The decoder state resets at each pass. End-of-input drain contributes to the frame counts but not the timed samples. The clock includes preemption, the callback and its rolling checksum. Do not interpret it as uninterrupted execution cycles or as end-to-end feed latency.

`/api/info` reports `bench_count` and one CSV string per completed pass in `bench`. Each row starts with total frames, DF17/18, DF0/16, Mode A/C and an ordered byte checksum. The remaining fields are total microseconds, p99 upper bound, maximum microseconds and blocks above 3,413 µs. The histogram uses 100 µs bins. A zero p99 means at least 1% of blocks were in the overflow bin. The checksum detects many repeatability differences but cannot establish frame correctness.

Order: `stock gate cache air 75 65 55 wide one header ac two fast ties offset mix max`, then the reverse. All 34 passes take about 126 seconds including warmup and capture. The remaining time allows collection before automatic rollback. During replay the ordinary receiver frame totals do not include the benchmark sink. Check receiver gaps, USB errors, dropped blocks and queue peak separately.
