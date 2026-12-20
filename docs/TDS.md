# Technical Design Specification: outdoor ADS-B receiver

**Revision 1.2 · ADS-B first, optional GPS/BDS second · Hardware qualification in progress**

This document defines the first firmware release for the Waveshare ESP32-P4-NANO-WIFI6-DB. It replaces the outdoor Raspberry Pi, not the indoor Ultrafeeder server. The goal is continuous, unattended 1090 MHz reception over 5 GHz Wi-Fi.

This is a hobby receiver on a trusted home LAN, not a mission-critical system. A brief interruption for an automatic restart is preferable to a silent loss of the feed. After initial installation, the owner must be able to update and recover the receiver over HTTP without a USB cable. Security controls such as HTTP authentication and TLS are not release requirements.

Use the numbered requirements below to guide implementation and review. **Must** identifies a requirement. **Starting values** are engineering estimates, not measured results. Record changes to requirements here with their rationale and verification impact. Record the exact hardware, software versions and measured results with each qualification run.

## 1. System boundary

The existing installation has operated for more than two years. The Pi runs Ultrafeeder's `readsb` with automatic gain. The indoor Ultrafeeder currently connects to the Pi using `30006,beast_in` (normally Beast Reduce). The replacement changes both the connection direction and the output policy.

```text
Outdoor enclosure                                    Indoor server

1090 MHz antenna → filter → RTL-SDR Blog V3
                                │ USB-A High-Speed
                                ▼
                         ESP32-P4 receiver
                         capture → demodulate → validate → Beast
                                │ SDIO
                         ESP32-C5 station ── 5 GHz Wi-Fi ──► Ultrafeeder
                               TCP client                  TCP :30004
                                                           readsb
```

| ID | Requirement |
| --- | --- |
| SYS-01 | Retain the antenna, 1090 MHz filter, RTL-SDR V3, enclosure and power supply. Verify power and temperature under the new load. |
| SYS-02 | Use native ESP-IDF and FreeRTOS on the P4. Use the onboard C5 for 5 GHz Wi-Fi only. |
| SYS-03 | Boot without operator input. Start reception independently of Wi-Fi, DHCP and server availability. |
| SYS-04 | Send validated Mode S frames and enabled experimental replies through one outbound full Beast TCP connection. Prefer current data to delayed delivery. |
| SYS-05 | Keep aircraft tracking, position decoding, visualization, message reduction and downstream distribution on the server. |

**Development order:** Phase 1 delivers live ADS-B to Ultrafeeder without GPS. Phase 2 adds the ATGM336H GPS/BeiDou (BDS) receiver only after the live-feed gate in §7.1. GPS is not a prerequisite for ADS-B deployment.

**Outside release 1:** MLAT (multilateration), Beast Reduce, an inbound Beast listener, raw I/Q streaming, secondary feeds, an aircraft dashboard and local aircraft storage. Preserve sample timing for future MLAT evaluation. Do not claim MLAT compatibility from timestamp format alone.

## 2. Hardware and software baseline

| Item | Selection and constraints |
| --- | --- |
| Board | Waveshare ESP32-P4-NANO-WIFI6-DB, ESP32-P4NRW32X, 32 MB PSRAM. Confirm flash size before selecting the OTA partition layout. |
| USB | Connect the dongle directly to the Type-A High-Speed host. The Type-C connector provides power, flashing and serial diagnostics. |
| Wi-Fi | ESP32-C5-MINI-1U with external dual-band antenna. Use ESP-Hosted and `esp_wifi_remote` over SDIO. Reserve GPIO18/19 for clock/command, GPIO14–17 for data and GPIO54 for C5 reset. |
| SDR | RTL2832U with R860 tuner and 1 PPM TCXO. Use the R820T2-compatible tuner path. Verify the actual dongle by probe, not USB ID alone. |
| Toolchain | Start from the Waveshare BSP and station example. The BSP requires ESP-IDF ≥5.5. Verify the P4 revision, C5 firmware and component combination together. |
| USB driver | Use `hardcoreerik/esp-rtl-sdr` v0.99 with the patches that `tools/build.sh` applies for qualification (see [P4-BASE.md](P4-BASE.md#build)). The first patch, `experiments/live-gain/v099.patch`, admits the alternate PID only after a positive tuner ID read. Stock v0.99 rejected the installed `0bda:2832` dongle. Require a positive tuner probe. |

Pin the ESP-IDF revision, component dependencies, driver commit and C5 firmware after qualification. Record the build configuration and partition table. Review licenses before importing code: the proposed driver is AGPL-3.0-only. Reference projects are not automatically approved dependencies.

The [board documentation](https://docs.waveshare.com/ESP32-P4-NANO-WIFI6-DB) confirms dual-band hardware. The [station example](https://github.com/waveshareteam/ESP32-P4-NANO-WIFI6-DB/tree/main/examples/esp_idf/03_wifistation) specifies a 2.4 GHz access point. A successful example build does not prove 5 GHz operation.

## 3. Capture and processing

### 3.1 Acquisition contract

- **RF-01:** Tune to `1090000000 Hz`. Target `2400000` complex samples/s. Use unsigned interleaved 8-bit I/Q (CU8): `I0,Q0,I1,Q1,…`. This is 4,800,000 bytes/s or 38.4 Mbit/s before USB overhead.
- **RF-02:** Disable direct sampling, tuner hardware AGC and RTL digital AGC. Start with automatic tuner bandwidth and 0 PPM correction. Keep the bias tee off unless the existing RF chain requires DC power and the filter and load support it.
- **RF-03:** Use multiple asynchronous bulk-IN transfers. Run device setup and recovery outside the USB event callback. Use event notifications or semaphores rather than polling.
- **RF-04:** Copy borrowed callback data into preallocated application-owned storage before returning. Pass block length, sequence, continuity status and first complex-sample index to the decoder. Never queue borrowed pointers.
- **RF-05:** Detect queue overflow, sequence gaps, invalid lengths, transfer errors and uncertain tuner state. Count each fault. Never join samples across a discontinuity. Reject data from an unconfirmed tuner configuration.

Use the actual number of complete I/Q pairs received, not the requested transfer size, for sample accounting. A short transfer is diagnostic evidence, not proof of a known number of missing samples. On overload, drop a complete block without blocking the USB callback. Mark the next delivered block discontinuous. Advance the sample index for known losses. For unknown losses, follow TIME-03.

### 3.2 Task and memory layout

Keep USB and DSP work independent of TCP send latency. Give each queue one producer and one consumer. The network task owns the socket. The receiver control task owns tuner changes and USB lifecycle operations. The decoder requests gain changes through that task.

| Work | Starting placement | Constraint |
| --- | --- | --- |
| USB events and acquisition | Core 0, high priority | Replenish transfers promptly. Never wait for network I/O. |
| Magnitude, demodulation, validation and Beast encoding | Core 1, high priority | Keep up with input continuously. Yield when no samples are available. |
| C5 management and TCP sender | Core 0, normal priority | Use bounded sends. Never stall the decoder. |
| Health supervision and maintenance | Either core | Observe independent progress counters. Keep flash operations out of the capture path. |

**Starting values:** four 16 KiB USB transfers, 512 KiB I/Q ring (about 109 ms), 320 complex samples of overlap, 64 KiB maximum frame queue and 4 KiB TCP staging. Use driver-supported DMA memory for USB and internal RAM for hot DSP data. Profile PSRAM for the ring. Adjust these values from queue high-water marks, CPU time and minimum free heap, not nominal PSRAM capacity.

### 3.3 Demodulation and validation

- **DSP-01:** Convert I/Q to magnitude, detect the Mode-S preamble, evaluate candidate sampling phases, then slice 56-bit or 112-bit frames. Prefer integer arithmetic in the hot path. Keep the decoder and Beast encoder independent of ESP-IDF so identical recordings can run on a desktop.
- **DSP-02:** Preserve incomplete frames across contiguous blocks. At 2.4 MS/s, a 120 µs long transmission spans 288 samples. Include the detector's look-ahead and emit each candidate start at most once across overlapping blocks.
- **DSP-03:** Support DF4, DF5, DF11, DF17, DF18, DF20 and DF21. Apply format-specific parity rules, including DF11 interrogator parity. Accept address-parity replies only against a bounded, expiring cache of independently confirmed ICAO addresses. The cache is not an aircraft tracker.
- **DSP-04:** Start without bit repair. Do not emit unvalidated candidates. Preserve legitimate repeated broadcasts. Do not suppress frames by aircraft, position or elapsed time.

Use the [2.4 MS/s phase-aware decoder](https://github.com/jstockdale/adsb-scope/blob/main/main/examples/adsb_receiver/mode_s_2400.c) as the primary reference. If sustained operation fails, compare the [2 MS/s phase-aware alternative](https://github.com/smhgzll/esp32-p4-sdr-media-center/blob/main/sdr7b/main/adsb.c) on equivalent recordings. Do not silently change rate or run a second production decoder. A rate change requires new timing, overlap and reception qualification.

### 3.4 Software autogain

**GAIN-01:** Use [readsb's built-in software autogain](https://github.com/wiedehopf/readsb#autogain) as the reference. Confirm the old Pi setting: `READSB_GAIN=auto` selects this algorithm; `autogain` selects Ultrafeeder's slower legacy script. Do not infer the old algorithm from the word “autogain.”

**GAIN-02:** Estimate noise and strong-signal levels over valid samples. Adjust one supported R860 gain step at a time with hysteresis and a settling interval. Reduce gain on sustained overload. Increase it only when noise and overload permit. Do not use aircraft count as a gain target. Confirm the applied step before reporting it. Exclude gaps and settling periods from decisions.

**GAIN-03:** Support fixed gain for comparison. Prefer the Pi's observed stable gain for initial trials; otherwise start near 40.2 dB at a supported step. Restore the last confirmed stable setting after a stream restart. Do not write every adjustment to flash. Calibrate thresholds against the chosen magnitude scale before adopting readsb constants.

### Advanced decoder settings

POST `/api/decoder` with exactly `{"mask":0,"persist":false}`. Set persist to true to save the startup byte in decoder_v1. Missing settings default to 55 (bits 0, 1, 2, 4 and 5), following readsb defaults. Weak starts, two-bit repair and Mode A/C stay off. The CACHE and RETRY bits are the closest local equivalents of readsb's unconditional known-address filter and multi-phase demodulation scoring. They are not exact equivalents. Bits 0 through 7 select extra address memory, timing retries, air-to-air replies, weak starts, single-bit repair, header recovery, two-bit repair and Mode A/C. Two-bit repair requires single-bit repair. Bits 4 through 7 also send candidates to Beast when forwarding is on. Keep them out of ordinary frame totals, address evidence and gain measurements.

Only GET /api/info includes receiver.decoder.options. Compare requested with active to detect a pending change. A null saved value means startup settings could not be read. The first accepted block starts a generation. A changed mask starts a new generation at a block boundary. Reapplying the same mask preserves counts. elapsed_s measures time since the generation started. Windows m15 and h1 include the current minute and 14 or 59 prior monotonic minutes. session covers the current generation. Each window contains counts and es_counts in bit order. Each successful path gets one credit. Divide only extra DF17/18 broadcasts (extra_es) by ordinary broadcasts (stock_es) for the clean percentage. Report experimental_es separately. These are path contributions, not verified additional aircraft.

## 4. Beast wire contract

**BEAST-01:** Send standard, unreduced binary Beast. No JSON, text delimiters, custom headers, statistics or log messages may enter the stream.

| Field | Encoding |
| --- | --- |
| Prefix | `0x1A` followed by `0x31` for Mode A/C, `0x32` for a 56-bit frame or `0x33` for a 112-bit frame |
| Timestamp | Six bytes, most significant byte first, 12 MHz receiver clock |
| Signal | One byte, normalized amplitude. For normalized mean signal power `p`, round `255 × sqrt(clamp(p, 0, 1))`. Do not encode dB directly. |
| Frame | Two-byte Mode A/C code, high byte first, or 7 or 14 Mode S bytes including parity. Send corrected bytes for repairs. |

**BEAST-02:** Double each `0x1A` in the timestamp, signal and frame. Do not double the prefix marker. Before escaping, records contain 11, 16 or 23 bytes. At 1,000 long messages/s, the unescaped payload is 184 kbit/s. This is why the P4 does not need Beast Reduce.

**TIME-01:** Maintain a 64-bit count of complex samples within a continuous capture epoch. Derive time from the preamble sample index, not USB callbacks, wall time, Wi-Fi or TCP delivery.

**TIME-02:** Match readsb's end-of-bit-56 convention for both Mode S frame lengths, including repairs. For Mode A/C use the leading edge of F1 and its normalized pulse amplitude. At 2.4 MS/s, one sample equals five 12 MHz ticks. The preamble plus 56 data bits takes 64 µs, or 768 ticks. Express the fractional preamble offset in ticks relative to the selected sample, exactly once.

```text
timestamp = (5 × preamble_sample_index + phase_ticks + 768) mod 2^48
```

**TIME-03:** On unknown sample loss or a new SDR stream, clear overlap, discard queued frames from the previous epoch and reset sample timing. Close the old TCP stream before sending the new epoch. A network outage alone must not reset the sample clock. Normal 48-bit wrap is not a fault.

References: [Beast format](https://wiki.jetvision.de/wiki/Mode-S_Beast:Data_Output_Formats), [readsb timing](https://github.com/wiedehopf/readsb/blob/dev/demod_2400.c#L511-L516), [readsb encoder and input parser](https://github.com/wiedehopf/readsb/blob/dev/net_io.c).

## 5. Network and server integration

**NET-01:** Use station mode, DHCP and a 5 GHz-only SSID. Confirm the associated band after reconnect. Use a stable LAN address for Ultrafeeder. Provide a persistent HTTP service for settings, diagnostics, firmware updates and recovery. If the saved network remains unavailable, offer a setup access point while station retries continue.

The four deployment inputs are `WIFI_SSID`, `WIFI_PASSWORD`, `BEAST_HOST` and `BEAST_PORT` (default `30004`). Keep credentials out of source control and logs. Keep HTTP management independent of the Beast destination and forwarding state.

**NET-02:** Maintain one outbound TCP connection. Enable TCP keepalive. Batch complete records for up to 10–20 ms initially, or flush when staging fills. Handle partial writes by continuing from the unsent byte. If a partial record cannot finish within the send deadline, close the connection. Never continue a partial record on a new socket.

**NET-03:** Drop complete records while disconnected. On backpressure, discard the oldest unsent complete records and count losses. Start with a one-second maximum queue age and a two-second send deadline. Flush stale application buffers on disconnect. Never replay an outage backlog or drop bytes from the middle of a live record.

**NET-04:** Retry Wi-Fi and TCP independently, indefinitely, with exponential backoff from one second to a maximum of 30 seconds. Reset backoff after stable recovery. Recreate the socket after loss of IP connectivity. Server failure alone must not reset Wi-Fi, USB or the board.

### Server cutover

1. Save the current Pi and indoor Ultrafeeder configuration for rollback.
2. Verify that the indoor host accepts TCP `30004` from the receiver LAN. In Docker bridge mode, publish `30004:30004/tcp` if necessary.
3. Remove only the old Pi `…,30006,beast_in` connector from the indoor configuration. Preserve unrelated connectors and feeder settings.
4. Set `BEAST_HOST` to the indoor server and `BEAST_PORT` to `30004`. Start the P4 with the existing dongle.
5. Confirm that indoor readsb receives valid messages and updates aircraft positions. Check that only one receiver path is active.

No replacement pull connector is needed. The [Ultrafeeder startup script](https://github.com/sdr-enthusiasts/docker-adsb-ultrafeeder/blob/main/rootfs/etc/s6-overlay/scripts/readsb) configures the Beast input listener. Port `30005` is full output and `30006` is reduced output, not the P4 destination.

**Rollback:** Stop the P4, reconnect the SDR to the Pi and restore the saved connector. Confirm reception before leaving the site.

## 6. Unattended operation

**OPS-01:** Supervise progress, not aircraft traffic. Quiet airspace is normal. Monitor completed USB bytes, decoder consumption and network delivery independently. Feed watchdogs only on evidence of task progress or a valid idle state.

| Condition | Recovery in order |
| --- | --- |
| Dongle absent | Wait for enumeration. Reapply frequency, sample rate, bias and gain after attachment. |
| USB stops while streaming | Check progress after one second initially. Stop and drain transfers. Restart the stream, then reinitialize the USB host if needed. |
| Decoder stops while input advances | Count the stall. Recover through the task watchdog if progress does not resume. |
| Access point or server unavailable | Follow NET-04. Keep processing samples. Do not enter a reboot loop. |
| C5 transport unresponsive | Reinitialize ESP-Hosted. Reset the C5 through the board support path if necessary. Reassociate and reconnect. |
| Sender stops making progress with queued data | Close the stalled connection and reconnect. Check that the sender resumes work or retries. |
| Fatal local fault or stalled recovery | Restart the P4 automatically if local recovery fails within a bounded time. Use the watchdog if software cannot restart. Limit restart frequency. Record the reset cause. |
| Repeated crashes at startup | Stop the reboot loop. Keep HTTP recovery available without starting the receiver tasks. |

After a normal restart, restore the saved configuration. Resume capture and any forwarding enabled at startup without operator intervention. Report the reset cause and recovery state over HTTP. A responsive web page alone does not prove that the receiver works.

**OPS-02:** Expose concise serial diagnostics: firmware and C5 versions, uptime, reset reason, USB errors, measured sample rate, discontinuities, queue peaks, decoder time, accepted and rejected frames by format, gain, clipping, minimum free heap, Wi-Fi band and RSSI, reconnects, sent records and drops. Use indoor Ultrafeeder statistics for remote reception monitoring. Keep counters in RAM. Avoid per-message logs.

**OPS-03:** Support over-the-air (OTA) firmware updates and recovery over plain HTTP without authentication. Use two application slots and [ESP-IDF rollback](https://docs.espressif.com/projects/esp-idf/en/stable/esp32p4/api-reference/system/ota.html). Keep `/recovery` available independently of the main web interface and SDR operation.

Stop capture cleanly before an update. If the upload fails, resume the current application. Confirm a trial only after bounded checks of HTTP access, C5 communication and receiver task health. With an attached, supported SDR, verify capture and decoder progress. Accept a valid wait for an absent SDR. Do not require aircraft traffic or a reachable indoor server. If the trial fails or confirmation expires, automatically return to the previous working image.

A P4 reboot may leave USB VBUS powered. Check whether the dongle loses power during a restart. Verify recovery with the [board schematic](https://github.com/waveshareteam/ESP32-P4-NANO-WIFI6-DB/blob/main/hardware/schematics/ESP32-P4-NANO-WIFI6-DB.pdf) and actual hardware. If a hung dongle requires physical intervention, record this as an unattended-operation gap before considering a power-control hardware change.

**OPS-04 — SD history:** Keep live counters in RAM. Save a startup record and one summary per minute to an optional FAT32 card. Retain 43,200 records across boots, including interval fault counts, receiver and feed performance, UTC when synchronized, boot identity and uptime. Provide recent records and a paged CSV export over HTTP. Use only one low-priority storage worker. Do not write aircraft messages, raw samples or credentials. A missing, slow, full or damaged card must not gate capture, feeding, recovery or firmware confirmation. Do not format the card or replace unrelated files. Qualify under Q5-SD before deployment. See [operation and limits](P4-BASE.md#sd-card-history).

## 7. Qualification and release decisions

These are proposed acceptance targets, not completed tests. Record the firmware build, SDR identity, gain mode, input source, duration, counters and exceptions for each run. Do not compare full Beast frame counts directly with the old reduced stream.

| Gate | Evidence and pass criteria |
| --- | --- |
| Q1 — Pi baseline | Before removal, capture seven representative days if available. Record local readsb pre-reduction rates, positions, range, aircraft counts, signal levels, gain configuration and power. Save the server configuration. |
| Q2 — Board feasibility | Verify actual 5 GHz association and recovery on the target C5 firmware. Run USB capture at 2.4 MS/s for 24 hours with concurrent network activity. Require 4.8 MB/s nominal and zero unexplained discontinuities or overruns. Use RTL counter mode if supported; byte totals alone cannot prove continuity. |
| Q3 — Decoder | Replay identical CU8 recordings through the P4 decoder and reference readsb with comparable correction settings. Match by frame bytes and sample time. Target ≥95% of reference valid DF17/18 frames. Investigate unmatched frames. Verify parity rejection, block boundaries, gaps, quiet input, overload and gain stability. |
| Q4 — Protocol | Check known short and long frames with `0x1A` in every body field, timestamp wrap, phase offsets, partial writes and reconnects. Verify the actual indoor readsb accepts the stream without framing errors or stale replay. |
| Q5: Recovery | Interrupt the access point, DHCP, TCP peer and USB stream separately. Unplug and reinsert the SDR. Restart the server. Require automatic recovery without manual intervention or network-induced capture stalls. Verify HTTP access and fresh Beast delivery after recovery. |
| Q5: Local faults and HTTP recovery | Stall the decoder and sender separately. Test the watchdog reset path. Verify automatic recovery or restart and return of the saved feed. Test an interrupted upload and a failed trial boot. Verify that a working image remains reachable. After repeated crashes, install a working image through `/recovery` without a USB cable. Follow the [Q5 bench procedure](P4-BASE.md#q5-bench-procedure-hardware-checks-pending). Record boot IDs and restart causes. Verify fresh delivery to an isolated listener. |
| Q5-SD — Optional SD history | Benchmark the installed microSD card during capture and controlled outages. Apply the decision rules below. A failed experiment excludes SD storage, not the live receiver. |
| Q6 — Deployment | Run 72 hours on the bench, 48 hours enclosed under representative thermal load, then seven days outdoors. Verify supply voltage at the dongle, enclosure and SDR temperatures, power consumption and reception against comparable Pi periods. Investigate material range or position-rate regression. |
| Q7 — Endurance | Complete 30 days unattended without manual recovery, unexplained resets, sustained memory loss or unexplained capture drops. Account separately for planned interruptions and network discards. |

**Q5-SD test procedure — installed microSD card.** Qualify OPS-04 separately from the experimental offline workloads. Never replay stored records into the live Beast connection.

1. Check the board schematic and driver configuration for pin, SD host and DMA conflicts with C5 SDIO. Identify the card, bus mode, clock, filesystem and free space. Mount read-only first. Never format the card or overwrite existing files. If the card is not usable, report why and continue capture without it.
2. Establish a no-card-I/O baseline with 2.4 MS/s USB capture, decoding and 5 GHz traffic. Repeat each load for at least 10 minutes with the same recording or counter pattern. Use a separate low-priority writer, a bounded RAM queue and a new scratch file capped at 64 MiB. Stop before free space drops below 10%. Reuse only the scratch file. Verify its contents by readback and remove it after the test.
3. Compare event summaries, simulated encoded Beast traffic at the measured peak and twice that rate, and a short 4.8 MB/s raw-I/Q burst for diagnostic recording. Do not feed synthetic frames to Ultrafeeder. Compare 4 KiB and 32 KiB batches with a flush each second. Measure sustained throughput, median, 99th percentile and maximum write and flush latency, readback errors, queue peak and discarded data. Record CPU time, minimum free heap, USB errors, decoder drops and validated frame counts.
4. Disconnect only the station for 10 seconds, 1 minute and 5 minutes. Repeat with only the TCP peer unavailable. Compare storage disabled and enabled. Time recovery to the first fresh frame. Verify the outage log against the test timeline. Simulate a full card, a failed write and a stalled writer without filling the card. Confirm that capture and reconnect continue and the device can boot without a card.
5. For each workload, require zero new capture gaps, no loss of expected replay frames, no resets, no stale network replay and no recovery delay beyond the baseline variation. Require correct readback and no storage loss at twice the target event or frame rate. Check that queue capacity exceeds peak bytes/s multiplied by the longest measured storage stall. Report safe outage duration from usable bytes divided by measured bytes/s, and estimate daily writes and wear. A raw burst result does not qualify continuous recording.

**Decision:** Retain the SD history feature only if it preserves evidence across a reboot without affecting reception. Evaluate offline frame storage separately if it provides additional value. Even a fast card cannot make delayed aircraft reports current. Discard outage frames from the live path under NET-03.

**First implementation milestone:** prove Q2 with the actual board, V3 and C5 firmware before committing to a decoder port. Then qualify the decoder, Beast output, recovery and outdoor operation in that order. Retain the Pi as the rollback option through Q7.

### 7.1 Phase 2 — ATGM336H GPS/BDS

**Entry gate:** Complete Q1–Q4 without GPS. Before starting GPS integration, confirm that the P4 receives live aircraft transmissions and indoor Ultrafeeder displays updated aircraft positions from its Beast stream. Record the working firmware version and reception metrics as the comparison baseline. A recording replay or TCP connection alone does not pass this gate.

**GPS-01 — Hardware.** Reserve the following P4 pins during Phase 1. Do not require a connected module or initialize GPS in that phase.

| ATGM336H breakout | P4 connection | Purpose |
| --- | --- | --- |
| TXD | GPIO20, UART1 RX | Receive NMEA time and position reports |
| RXD | GPIO21, UART1 TX | Send configuration commands if needed |
| PPS | GPIO22, timer capture input | Measure the one-pulse-per-second reference |
| GND | GND | Common reference |
| VCC | Supply specified for the actual breakout | Verify before wiring |

Confirm the breakout exposes PPS and accepts the selected supply. Verify 3.3 V signal compatibility and PPS polarity. The [ATGM336H-5N31 example breakout](https://universal-solder.ca/downloads/UNIVERSAL-SOLDER_26793_ATGM336H_GPS___BeiDou_Module_Rev_A.pdf) does not establish the wiring of every variant. Start with 9600 baud, 8N1 and 1 Hz NMEA reports.

**GPS-02 — Time and position.** Validate NMEA checksums and time validity before setting system UTC. Use hardware timer capture for PPS. Associate pulses with UTC only after verifying the module's pulse-to-message timing. Report fix quality, satellite count, position, altitude, data age and PPS status through local diagnostics. Mark stale or invalid data unavailable. Do not add GPS records to Beast or override Ultrafeeder's configured site coordinates.

**GPS-03 — Isolation.** Missing hardware, malformed serial data, loss of fix or loss of PPS must not block boot, trigger a receiver restart, prevent OTA confirmation or interrupt capture, decoding or TCP delivery. Keep TIME-01 through TIME-03 unchanged. PPS references the P4 clock, not the RTL-SDR sample clock. MLAT remains out of scope.

**Phase 2 acceptance:** Boot with the module absent and with no fix. Acquire a valid fix and compare reported UTC and position with a known reference. Interrupt and restore UART and PPS separately. Verify that diagnostics reflect each loss and recovery without a GPS-induced sample gap, Beast timestamp reset, TCP reconnect or reboot. Compare reception with the Phase 1 baseline. Apply Q5–Q7 to the firmware and hardware configuration selected for deployment.

## 8. Implementation references and evidence limits

| Reference | Use and limitation |
| --- | --- |
| [Waveshare ESP-IDF guide](https://docs.waveshare.com/ESP32-P4-NANO-WIFI6-DB/ESP-IDF) and [ESP-Hosted](https://github.com/espressif/esp-hosted-mcu) | Board setup and C5 transport. Verify the exact firmware pair on 5 GHz. |
| [RTL-SDR V3 guide](https://www.rtl-sdr.com/rtl-sdr-blog-v-3-dongles-user-guide/) and [R860 designation](https://www.rtl-sdr.com/the-r860-will-replace-the-r820t2-same-chip-different-name/) | Bias supply and tuner compatibility. Confirm the installed filter and dongle revision. |
| [ESP-IDF USB host](https://docs.espressif.com/projects/esp-idf/en/stable/esp32p4/api-reference/peripherals/usb_host.html), [driver API](https://github.com/hardcoreerik/esp-rtl-sdr/blob/v0.99/docs/API.md) and [V3 profile](https://github.com/hardcoreerik/esp-rtl-sdr/blob/v0.99/docs/BLOG_V3_PROFILE.md) | Asynchronous capture, borrowed data and lifecycle. Check the [published rate matrix](https://github.com/hardcoreerik/esp-rtl-sdr/blob/v0.99/docs/captures/tab5_rate_matrix_2026-10-01/README.md) before interpreting throughput claims. |
| [Headless P4 receiver](https://github.com/nonlineartom/esp32-P4-1090-ASB-D-) and [adsb-scope decoder notes](https://github.com/jstockdale/adsb-scope/blob/main/docs/DECODER.md) | Queue handling and recorded-signal comparisons. Neither establishes the performance of this board and dongle combination. |
| [Ultrafeeder configuration](https://github.com/sdr-enthusiasts/docker-adsb-ultrafeeder#optional-networking-parameters) | Confirm the deployed image's port mapping and old gain mode before migration. |
