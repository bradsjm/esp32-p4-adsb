# ADS-B receiver bench results — 2026-12-15 UTC

**The installed receiver streams at 2.4 MS/s after a driver change. Q2 remains open.** The P4 ran a USB measurement program, not an ADS-B receiver application. The P4 associated on 5 GHz. The uninterrupted 24-hour run is in progress. Outdoor reception is untested. Keep the Pi in service. These results apply to the hardware on the office Mac, not to every V3 dongle.

## Hardware and firmware

- `esptool 5.3.0 --no-stub flash-id` identified ESP32-P4 v3.2, 40 MHz crystal and 16 MiB flash. The probe reported 400 MHz CPU and 33,554,432 bytes of PSRAM. Secure boot and flash encryption were disabled.
- The original table at `0x8000` has one application, `factory` at `0x110000`, size `0x900000`. The original app identified itself as `esp-brookesia`, `3f70f52-dirty`, IDF v6.0.1. With erase approval, the probe replaced that app. There is no saved factory image. The bootloader, partition table, NVS, storage and C5 firmware were not rewritten. The existing table has no A/B OTA slots.
- The Mac's PlatformIO Python symlink was broken. Flash and UART operations used the installed Python 3.13 interpreter with esptool and pySerial 3.5 from PlatformIO. Firmware bytes went through SSH standard input, with SHA-256 checked before writing and flash verification after writing. UART: `/dev/cu.wchusbserial5CF71853241`, 115200 baud. The program accepts digits `1`–`6` for the six rates below; `4` selects the target. Reset defaults to `4`.
- Built locally with `espressif/idf:v5.5.4` for ARM64, target `esp32p4`, minimum chip revision 3.1. [Probe source](../spikes/hardware-qualification/main/probe.c) and [configuration](../spikes/hardware-qualification/sdkconfig.defaults). RF app SHA-256: `4639cd26e1b77284d2aafad3f07da5d366a9a08b88da8ea62db42e496a31b51a`. The test used the board's existing bootloader and partition offsets, **not** the generic offsets from the example build.

## USB and tuner: blocker found and reproduced

[esp-rtl-sdr v0.99](https://github.com/hardcoreerik/esp-rtl-sdr/tree/f24844cf579fab1b74137edc80901f1c502cc478) received a new-device event but rejected the receiver. Descriptor logging identified `0bda:2832`, USB class 0, on the High-Speed root port. The upstream probe gate expects `0bda:2838`. Enabling hub support did not resolve this.

The [qualification patch](../spikes/hardware-qualification/rtl2832.patch) admits `0bda:2832` only after a completed R820-family identification read matches the driver's `0x96` or `0x69` check. It does not change the EEPROM or force an unverified profile. The driver then reported `blog_v3_r820t2`, `hs=1`, 29 nominal gain steps from 0 to 49.6 dB and applied manual gain 40.2 dB. The probe did not request bias power. The driver logged 1090 MHz tuning, 3.57 MHz IF and a 2.4 MS/s rate register readback of `0x03000000`, as expected. This confirms configuration, not RF calibration or sensitivity.

Four endpoint-zero STALL messages occurred during initial setup. Initialization continued. These were control requests, separate from bulk streaming errors. Their precise cause remains open. Record the rejected control requests before treating the startup sequence as qualified.

## Capture, restart and CPU measurements

Four 16,384-byte transfers, callback delivery, USB task on core 0, no network. Each row uses a steady interval of about five seconds after the first report, not a sustained maximum. Rates use actual complete CU8 pairs divided by elapsed callback time. Six stop/start transitions succeeded on one USB host installation. The final transition returned to 2.4 MS/s.

| Requested samples/s | Delivered samples/s | Magnitude loop cycles/pair |
| ---: | ---: | ---: |
| 1,024,000 | 1,023,998 | 12.17 |
| 2,000,000 | 1,999,994 | 12.05 |
| 2,048,000 | 2,048,000 | 12.01 |
| 2,400,000 | 2,400,000 | 12.05 |
| 2,560,000 | 2,559,986 | 12.04 |
| 3,200,000 | 3,199,973 | 12.05 |

The first target run delivered 240,287,744 bytes in 50.080 s including startup. At 35.056 s after returning to target it had delivered 168,165,376 bytes. Reported transfer errors, timeouts, overruns, consumer drops, short transfers, callback sequence breaks and flagged blocks were zero. Minimum free internal heap reached 491,043 bytes. Startup included a callback interval as long as 23.261 ms at the target rate. The first rate window was low; do not count tuning and gain changes as continuous samples.

The magnitude-squared loop centered each byte at 128, squared I and Q and summed the result. At 400 MHz, 12.05 cycles × 2.4 million pairs/s is about **7.2% of one core**. This excludes queue copies, preamble detection, slicing, CRC, TCP and Wi-Fi. It is not a complete decoder benchmark. This probe consumed borrowed data synchronously, not through the proposed production queue.

## RTL2832U counter experiment

A temporary second build selected the [RTL test pattern](https://github.com/rtlsdrblog/rtl-sdr-blog/blob/master/src/librtlsdr.c) with demodulator page 0, register `0x19 = 0x03` before bulk submission and omitted the gain change. The callback checked every adjacent byte modulo 256, including transfer boundaries. This detects many losses but misses gaps that are multiples of 256 bytes. A mismatch count is not a count of lost samples.

The first five seconds had **3,672 mismatches**. The count held at 3,672 through 85.152 s and 408,715,264 bytes. After a controlled stop/start it reached **3,670** in the first five seconds and then held steady through 40.071 s (192,331,776 bytes). USB transfer errors and sequence breaks stayed at zero. The repeat suggests a transient when switching modes; it does not prove that explanation. Locate the last bad byte, check startup buffering and establish a valid-data boundary before the long run. Do not count this as a lossless pass.

After the experiment, the original RF probe rebuilt with the same SHA-256. Flash verification succeeded. At 10.016 s it reported 2,399,999 samples/s, 40.2 dB gain, zero transfer errors and zero drops. This was the program running before the C5 experiment below. Independent static review confirmed the USB error reporting, PID guard and counter comparisons.

## Reference decoder and network checks

Tests used a separate, read-only `--network none` container from the running Ultrafeeder image `sha256:6094e5994c8ad84269c23f0b6c037d1119555f23a3c034306ea17d008d54984e`, readsb 3.16.22 (`5a43f40`). No synthetic traffic went to the operational feed.

- `readsb --device-type ifile --iformat UC8 --ifile - --no-fix --stats --quiet`: generated 1,000 copies of `8D40621D58C382D690C8AC2863A7`, 200 at each of five offsets on a 12 MHz grid, averaged to 2.4 MS/s. All 1,000 passed CRC. Flipping the final bit produced zero accepted frames. The file reader reported 2,448,000 samples processed, 42,368 lost and exit 1 at EOF on both runs. Padding to 65,536-sample alignment changed the loss report to 65,536 without changing acceptance. The [file reader](https://github.com/wiedehopf/readsb/blob/5a43f40/sdr_ifile.c) requests shutdown at EOF and [the wrapper](https://github.com/wiedehopf/readsb/blob/5a43f40/readsb.c#L608-L614) can request an abnormal exit on return. Treat only the frame counts as evidence. This was not a clean process exit or a P4 replay comparison.
- `readsb --net --net-bind-address=127.0.0.1 --net-bi-port=30004 --net-bo-port=30005 --no-fix`: **12/12** expected Beast frames matched byte-for-byte on output. Cases included 56- and 112-bit frames, escaped `0x1A` in timestamps, amplitude and payload, 48-bit timestamp wrap, three-byte writes and reconnects after truncated frames. This tests readsb and the host generator, not P4 networking or queue recovery.
- Live container: one configured `30006,beast_in` connector and a listening internal TCP `30004`, but **no host port mapping for 30004**. No server changes were made. Verify the LAN route and restrict access when enabling the P4 input. A 900-second readsb snapshot showed 94,902 messages and 28,871 positions. This aggregate is not the Pi's local pre-reduction baseline.

## Q2 follow-up: 5 GHz and simultaneous USB counter run

**24-hour capture completed.** This build streamed the RTL counter pattern, not aircraft I/Q. It sends 512-byte ICMP echo requests to the local gateway once per second. This exercises SDIO, DHCP and bidirectional IP traffic, not TCP congestion or an actual Beast stream. No C5 firmware or live server changes were made.

- The Waveshare IDF 5.x example selects ESP-Hosted 1.4.x. Its [1.4.7 Kconfig](https://github.com/espressif/esp-hosted-mcu/blob/d24d1dc3f709965fa61e3a1304c0896a9f3d497c/Kconfig) excludes C5 from SDIO. Host 2.13.1 connected but warned about the older coprocessor. The C5 version query returned **2.12.9**. Setting the band before Wi-Fi start returned `0x3002` (not started).
- Final combination: IDF 5.5.4, [ESP-Hosted 2.12.9](https://components.espressif.com/components/espressif/esp_hosted/versions/2.12.9), [esp_wifi_remote 1.6.5](https://components.espressif.com/components/espressif/esp_wifi_remote/versions/1.6.5), unchanged C5 2.12.9. SDIO slot 1, 4-bit, 25 MHz, D0–3 GPIO14–17, clock 18, command 19, reset 54. The probe starts Wi-Fi before selecting 5 GHz only. The new image passed flash verification. SHA-256 `a15d1c76d1450084fad851cb8527f1ffa3455f2d5cdad6b6c6fe3cfcb275a66d`.
- Last bad byte transition, zero-based: **3,756** on initial start, controlled restart and matched-host boot. Counts differed (3,659, 3,692, 3,662). Treat the first 16,384-byte transfer as startup for this counter test. Keep its errors visible; `late` counts every mismatch from the next transfer, including its first byte. This does not establish the cause or an RF settling time. A host harness compiled the actual callback and passed 40 cases covering boundaries, interior errors and gaps including 256 bytes.
- Baseline at approximately **2026-12-15 01:48:27 UTC**: stream uptime 75,600 ms, 362,872,832 bytes, channel 36, −57 dBm, one lease, 31 gateway replies, no misses, `late=0`. At 01:50:18 UTC: 893,075,456 bytes, 2,400,001 pairs/s in the latest window, 141 replies, no misses, no disconnects, no reported bulk errors, drops or post-startup mismatches.
- [UART measurements](soak-20261215.log) start at 01:49:22 UTC. The logger stops after a network record at stream uptime ≥86,475,600 ms, expected **2026-12-16 around 01:48:30 UTC**. The probe continues until reset. Compare cumulative counters with the baseline and check time progression, about 414.72 GB of additional data, channel, leases, gateway replies and minimum free heap. A reset, lost network activity, changed gateway, new transfer errors, drops or counter mismatches prevent an uninterrupted pass. A broken logging session leaves the interval unverified.

**Final counter result:** The last report at 2026-12-16 01:48:30 UTC completed 86,402.721 seconds after baseline. Across 17,195 report groups, stream time and byte count advanced continuously. The longest report interval was 5.039 seconds. The receiver added 414,731,321,344 bytes (2,399,990 pairs/s), with no reported USB errors, timeouts, short transfers, overruns, drops, sequence breaks or post-startup counter mismatches. The modulo-256 counter cannot detect a whole multiple of 256 lost bytes. Channel 36 stayed associated (−60 to −55 dBm), with one lease, no disconnects, 86,392 additional gateway replies and 10 misses. This qualifies the counter workload only.

**Review limitations:** This bench build does not reconnect or retarget ping after a gateway change. A continuous run does not qualify recovery. The generated Wi-Fi settings enable NVS initialization despite the runtime init flag. The probe checked `WIFI_STORAGE_RAM` before accepting credentials via UART and did not embed credentials in the image. The C5 can independently log the SSID. Disable `CONFIG_WIFI_RMT_NVS_ENABLED` in the next build and verify the generated settings. Test bounded reconnect and gateway changes separately. Reflashing would interrupt this run and require reprovisioning.

## Recovery and decoder bench builds — December 15

The interim run was accepted for parallel development, not as a completed Q2. At 16:34:54 UTC the original image still reported zero late mismatches, overruns, USB errors and disconnects after 255,659,327,488 bytes. There were 53,210 echo replies and eight misses. The following changes were built separately and installed after the counter run.

- **Recovery:** The station task retries without blocking capture. It checks 5 GHz and the DHCP gateway, replaces the echo session when the route changes, and allows 30 seconds for association and DHCP. Delays increase from 1 to 30 seconds and reset after 30 seconds of healthy operation. Fresh generated configurations disable remote Wi-Fi NVS. A host harness with simulated time and network calls exercised a disconnect and gateway replacement, synchronous connect failures, no DHCP response and repeated disconnect events. The C5, real DHCP timing and outage recovery still need a hardware check.
- **RF:** The fixed 2.4 MS/s build requests 40.2 dB. It waits for the first complete, unflagged callback labelled 40.2 dB, discards that settling block, and puts subsequent valid transfers into a 512 KiB PSRAM queue without waiting. The driver patch numbers completions before slot allocation so failed transfers and unavailable slots cause gaps. Core 1 drains complete frames before clearing overlap. A full queue advances the clock by the known sample count. A driver gap or unusable transfer starts a new epoch. A simulated four-slot queue with the actual C decoder preserved three short frames and their expected timestamps across one overflow and one driver gap. The serial `DSP` line reports consumed blocks, rejected or dropped blocks, gaps, validated frames, combined DF17/18 count and maximum block processing time. Compare average consumption with about 293 blocks/s and watch for drops. A single block above 3,413 µs does not by itself indicate loss. This probe counts frames; it does not send Beast or adjust gain.
- **Host checks:** GCC compiled the portable C decoder with warnings as errors. The synthetic readsb corpus above yielded 1,000 exact byte and timestamp matches against the generator and zero accepted frames after parity corruption. Additional generated checks covered all five phases, every sample split of short and long frames, 560 individual bit flips of the reference broadcast, supported formats, DF11 parity, address-cache seeding and expiry, repeats, gaps, truncation, saturation, random noise and 1,000 DF17 frames with added noise. These results do not measure real RF sensitivity, P4 CPU load or readsb-relative reception.

**Build and review:** ESP-IDF 5.5.4 built the standalone RF probe, Wi-Fi counter probe and Wi-Fi decoder probe. Independent static reviews passed for network recovery, decoder timing and USB queue ownership after the settling and gap fixes. These checks do not qualify live reception or reconnect behavior.

## Live decoder — December 16: throughput failed

The original 24-hour run had finished. Confirmed P4 v3.2 and the existing partition table. The rebuilt app includes the build date. Verified SHA-256 `282c0430700d04e4d3f3d76d553eaf9d215a01d757dda8d109ad586da06a8c55` before transfer and on the Mac. Wrote 821,616 bytes at `0x110000` only. Esptool verified the flash digest. The board now runs the RF probe, not the counter.

| Stream uptime | Delivered blocks | Decoded blocks | Dropped blocks | Drop fraction |
| --- | ---: | ---: | ---: | ---: |
| Before Wi-Fi, 15.083–75.335 s | 17,606 | 13,502 | 4,104 | 23.31% |
| Channel 36, 100.484–125.591 s | 7,336 | 5,605 | 1,732 | 23.61% |

Counts are differences between independently sampled counters. One block was already pending at the start of the Wi-Fi window. The worker sustained about 223 blocks/s versus 292 delivered. Worst observed decode time was 13,379 µs. USB reported one sequence break before the first observation, no further breaks, no flags, errors, timeouts, short transfers or overruns. The reported RF rate was about 2.394 MS/s at 40.2 dB. No validated frames were reported by 125.591 s. This does not establish antenna performance or the cause of the rate difference. Profile the decoder and handoff before changing rates or increasing buffering.

Wi-Fi associated on channel 36 at −59 to −60 dBm. The first 29 gateway requests received replies. No disconnect occurred. The probe has no command to induce a station disconnect. Reconnection and DHCP gateway replacement remain unverified on hardware. No shared AP or server was changed.

## Decoder profiling and second RF build — December 16

A temporary timing build replayed each RF block through three paths. Across 2,048 blocks the mean times were 1.080 ms for magnitude conversion alone, 2.760 ms including the initial pulse test and 4.224 ms for full decoding. The budget is 3.413 ms at 2.4 MS/s. The three-pass profiling task exceeded the budget and triggered a watchdog warning. It was removed before the next run.

The revised decoder batches up to 224 samples, scans the contiguous mirrored window with local offsets and combines repeated phase coefficients. GCC host checks matched the prior decoder on all 2,997 emitted events from 3,000 generated inputs with varied noise and block sizes. The reference corpus still produced 1,000 exact matches and zero accepted parity-corrupted frames. Independent static reviews passed for the decoder and station test. The new `mean_us` field covers the most recent completed group of 256 blocks, not the whole session.

ESP-IDF 5.5.4 produced a verified 822,288-byte application at `0x110000`, SHA-256 `5053eebdd3c7072ce6d9063aa366d456ee660a0f3e07c77b6ff5d0a06b3421a8`. After provisioning, send uppercase `D` once over UART to disconnect only the station. Confirm the disconnect count increases, a new lease appears on 5 GHz, gateway replies resume and USB and DSP counters continue without gaps. This does not test a different gateway or a prolonged AP failure.

**Optimized RF result, without Wi-Fi:** At 296.278 seconds the receiver reported 1,422,016,512 bytes, 2,399,999 pairs/s in the last window, 86,793 processed blocks, no decoder drops or gaps, no USB errors or overruns, and the same single startup sequence break seen at the first report. The latest mean was 1,648 µs and the highest block time was 1,811 µs. There were zero validated frames. The decoder kept up under this input, but reception and performance with active aircraft traffic are not established. The credential prompts expired after reboot. The disconnect command passed host simulation only. No SD card access occurred; see [Q5-SD](TDS.md#7-qualification-and-release-decisions).

## Optimized RF and Beast output — December 16

The P4 benchmark used two 512-block captures and repeated each comparison in both orders. Early preamble rejection plus five-way phase and four-way magnitude loop unrolling reduced mean processing time from 1,868 to 1,662 µs on the second capture with three injected frames per block. All 1,536 injected frames and timestamps matched in each run. Synthetic frames stayed off the production network.

The optimized RF probe then accepted 810 live frames (458 DF17/18) in 306.36 seconds on channel 36. It processed 1.47 GB at 2.4 MS/s without new sequence breaks, decoder drops or Wi-Fi disconnects. This run measured Wi-Fi with gateway pings, not TCP delivery.

The RF build now supports an outbound IPv4 Beast connection. The signal byte estimates payload RMS from whole magnitude bins, normalized to a CU8 radius of 128 and saturated at 255. It is not calibrated RF power. A 512-record FIFO and 4 KiB staging buffer isolate the decoder from TCP. The sender discards disconnected records and limits queue age to one second. A partial record must finish within the two-second send deadline or the socket closes.

**Beast qualification:** ESP-IDF 5.5.4 RF image SHA-256 `189c18a916bd7ab24e0fed83f8429af45c0cd009e3428820a8dc450dd17209df` passed flash verification on the P4. Host checks matched 10,000 independently encoded records. Local TCP tests delivered 300 records across three connections per run. Fault injection covered partial writes, queue overflow, stale records, timeouts, refused connections, epoch changes and terminal USB disconnect. The single-session probe stops output on USB detach; it does not reinitialize the receiver.

**Live feed:** With the V3 at 40.2 dB and 2.4 MS/s, the first recorded connected window (50.298–181.031 seconds uptime, channel 36) contained 219 new frames including 114 DF17/18. The socket accepted 219 additional records, 234 total. The 64 disconnected drops did not increase. No new capture breaks, decoder gaps, USB errors, Wi-Fi disconnects or missed gateway replies occurred. Peak decoding took 2,406 µs. Docker published TCP 30004; the new readsb socket's received byte counter rose from 358 to 5,291 across separate server checks. This verifies transport, not independent position attribution or a 24-hour run. Existing connectors were not changed. Wi-Fi provisioning remains RAM-only.

## Q5-SD — microSD benchmark, 2026-12-16 (partial)

The installed 16 GB FAT32 card had 15,925,927,936 bytes free and 8 KiB clusters. The P4 used four-bit SDMMC slot 0 at 40 MHz. The C5 used slot 1 on the same controller. The temporary ESP-IDF 5.5.4 probe ran live 2.4 MS/s reception, decoding and Beast output over 5 GHz Wi-Fi while a low-priority task wrote generated patterns. It reused one new 64 MiB file, synced about once per second and at each pass end, then closed, reopened and verified every word. All 256 MiB matched. The probe removed the file without formatting the card.

Rates use decimal MB/s. Write rates include sync time. Latencies are median / 99th percentile / maximum in milliseconds. The last two passes targeted 4.8 MB/s; neither kept up.

| Pass | Batch | Write MB/s | Read and verify MB/s | Write latency (ms) | Sync latency (ms) |
|---|---:|---:|---:|---:|---:|
| New file | 4 KiB | 2.484 | 6.498 | 1.012 / 5.948 / 70.312 | 3.938 / 21.708 / 21.708 |
| Overwrite | 32 KiB | 3.155 | 9.242 | 8.137 / 27.892 / 41.761 | 1.259 / 15.498 / 15.498 |
| Paced overwrite | 4 KiB | 3.000 | 6.539 | 1.004 / 5.410 / 71.986 | 1.252 / 5.640 / 5.640 |
| Paced overwrite | 32 KiB | 3.925 | 9.242 | 8.053 / 11.350 / 99.895 | 1.227 / 1.593 / 1.593 |

Between telemetry samples at 100.577 and 221.474 seconds uptime, the receiver decoded 119 frames and sent 119 records. No new USB errors, overruns, sequence breaks, decoder drops or gaps, Wi-Fi disconnects or Beast losses appeared. The maximum USB callback interval rose from 22.926 to 64.468 ms. Gateway misses rose from 9 to 12; misses also occurred before writes began. The run does not establish their cause. The original Beast firmware passed flash verification after restoration. The P4 reconnected and sent three records; the new readsb socket received 55 bytes.

**Decision:** The tested configuration cannot sustain continuous raw I/Q recording. The first pass also allocated the file, so the rate difference cannot be attributed to batch size alone. Diagnostic logging and offline Beast storage remain candidates, not qualified features. The short test did not cover the ten-minute workloads, repeatable input, queue sizing, controlled outages, storage faults or card endurance specified in [Q5-SD](TDS.md).

## Remaining qualification

- **Q1:** Obtain the Pi's local seven-day baseline, gain settings and power readings. The server snapshot cannot substitute for them.
- **Q2:** The 24-hour counter run passed. Verify Wi-Fi recovery. Repeat with representative TCP traffic before relying on this result for deployment.
- **Q3–Q4:** The optimized probe decoded live broadcasts with Wi-Fi active. Q2 recovery remains open. Establish sensitivity with a known RF input. Compare real recordings and P4 output against readsb, then verify live positions on the server. GPS remains deferred.
- **Q5–Q7:** Controlled stream restarts do not prove unplug recovery. No AP, DHCP, server or power interruptions, OTA rollback, thermal, enclosure, outdoor or long-duration tests were conducted.

## Rebuild the RF probe

Use ESP-IDF 5.5.4. Place the pinned driver checkout outside the probe directory. Apply `rtl2832.patch` from its root with `git apply /absolute/path/to/rtl2832.patch`. From `spikes/hardware-qualification/`, run `IDF_TARGET=esp32p4 IDF_COMPONENT_MANAGER=0 idf.py -D EXTRA_COMPONENT_DIRS=/absolute/path/to/esp_rtl_sdr build`. Use a fresh build directory and configuration. The patch is for the pinned driver revision. The counter experiment is off by default. For the concurrent build, put the three pinned component directories (`esp_rtl_sdr`, `esp_hosted`, `esp_wifi_remote`) under a common component directory. Use a separate build and SDKCONFIG, set `EXTRA_COMPONENT_DIRS` to that parent, and add `-D SOAK=ON -D 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.soak'`. For the decoder plus Wi-Fi, use the same three components and `-D SOAK=ON` but set `-D 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.soak;sdkconfig.rf'` in a fresh build and SDKCONFIG. To enable Beast, append a local defaults file to the RF defaults list. Set `CONFIG_BEAST_HOST="<server IPv4 address>"` and `CONFIG_BEAST_PORT=30004` in that file. A blank host disables the sender. Confirm `CONFIG_ADSB_COUNTER_SOAK` is unset in the RF build and enabled in the counter build. Confirm `CONFIG_WIFI_RMT_NVS_ENABLED` is unset in both. Do not reuse a generated SDKCONFIG between variants. After `C5 READY`, send `W` at 115200 baud, wait for `SEND96`, then send the SSID and password as two zero-padded fields of 32 and 64 bytes, respectively, without a newline. Verify the actual partition table before any flash operation.
