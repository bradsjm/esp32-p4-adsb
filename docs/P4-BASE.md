# P4 receiver firmware 0.15.0

This bench build runs with or without an SDR. It decodes Mode S messages locally and reports frame counts. It can forward validated frames to Ultrafeeder. It does not track aircraft. This hobby receiver replaces the outdoor Raspberry Pi on a trusted home LAN. Plain HTTP without authentication is intentional for settings, diagnostics and firmware updates.

**Unattended operation target:** After initial installation, use HTTP for upgrades and recovery without a USB cable. If a fatal local fault prevents normal operation, the receiver should restart automatically rather than hang or silently stop forwarding. A normal restart should restore the saved feed. Repeated crashes should leave the HTTP recovery page available. The [deployment requirements](TDS.md#6-unattended-operation) still need hardware verification.

## Build

Install Git, Bun, Node.js 22.12 or later and Docker. Run `./tools/build.sh` from the project root. It builds the embedded UI and `firmware/build/adsb_p4.bin` for the Waveshare ESP32-P4-NANO-WIFI6-DB. The build uses ESP-IDF 5.5.4 with ESP-Hosted 2.12.9, C5 firmware 2.12.9, esp_wifi_remote 1.6.5 and SDIO at 25 MHz. It does not update the C5.

The first build downloads [esp-rtl-sdr v0.99](https://github.com/hardcoreerik/esp-rtl-sdr/tree/f24844cf579fab1b74137edc80901f1c502cc478) (AGPL-3.0-only). The build verifies the revision and applies `experiments/live-gain/v099.patch`, `components/autogain/continuous-v099.patch`, `firmware/live-stream.patch` and `firmware/recovery.patch` in order. It upgrades only an exact match of the previous generated driver. The driver numbers USB completions and requires a positive tuner probe for 0bda:2832.

### Bench timing

Use `ADSB_PROFILE=ON ./tools/build.sh` for the diagnostic image only. Run `./tools/build.sh` to build without the scheduler hook. Check the ELF digest, not the version number, to distinguish these builds.

In the diagnostic build, `receiver.decoder` reports `scheduled_us` and `off_core_us` for combined decoding and measurement. The subset `meter_scheduled_us` and `meter_off_core_us` covers the measurement stage alone. Each pair sums to the elapsed mean over the same 256 blocks before rounding. These fields are absent until a timing window completes. Evaluate the meter only with shadow monitoring active.

Off-core time runs from selection of another task on core 1 until the decoder is selected again. Scheduled time includes memory stalls, interrupts that return directly and dispatch overhead outside those boundaries. It is not exclusive CPU time. Compare the 200 µs meter target against elapsed time, not scheduled time.

## USB acquisition

Connect one high-speed RTL-SDR Blog V3 to USB-A before or after boot. The owner starts capture at 1090 MHz with the selected fixed gain (40.2 dB unless configured). The driver disables RTL AGC and sets manual gain in one drained startup transaction. The receiver excludes six matching blocks before decoding. The receiver then measures unsigned 8-bit I/Q pairs. Unplugging stops delivery. Leave the P4 powered and reconnect the dongle to start a new stream. WiFi and OTA confirmation do not depend on a tuner. Recovery mode skips USB. An update waits up to five seconds for capture to stop before writing flash. Failed updates release the pause.

The USB driver keeps four 16 KiB DMA buffers across stops. After all transfers retire, it can reuse the buffers with the current device. A failed live gain write stops the stream and starts recovery without a reboot. Check `receiver.gain_error` for the last live gain failure. Later restart errors update `receiver.last_error` separately.

Check **Overview** for the measured rate and **Diagnostics** for boot totals. The `receiver` object in `/api/info`, `/api/state` and `/api/metrics` reports target and measured rates in pairs/s, frequency in Hz, gain in tenths of a dB and the last driver error code. The rate starts at zero until a full measurement window completes. A sequence gap counts one discontinuity, not a known number of missing samples. A zero error count does not prove lossless capture.

### Local decoder

**Overview** shows the decoder state. **Diagnostics** lists the total number of validated DF17 and DF18 frames since boot. This is a subset of the Mode S total, not an aircraft count. The decoder also accepts DF4, DF5, DF11, DF20 and DF21 with format-specific parity checks. If the first slice fails, the decoder tries the adjacent payload phases within the same five-tick sample. Each retry must decode DF17 or DF18 with a valid CRC. It keeps the preamble timestamp and emits at most one message per candidate. It does not repair bits.

**Diagnostics** and `receiver.decoder` in all three diagnostics endpoints report:

- `available`: the worker started. If unavailable, USB acquisition and management can still run.
- `active`: the worker processed a complete block in the current stream, even if no aircraft transmitted.
- `blocks`, `frames` and `df17_18`: processed blocks, validated Mode S frames and the DF17/18 subset since boot.
- `queue_peak` and `dropped`: peak outstanding blocks including the worker's block, and whole blocks discarded when the 512 KiB PSRAM queue was full.
- `mean_us` and `peak_us`: mean decode time for the last complete group of 256 blocks (null until then) and maximum time since boot. At 2.4 million pairs/s, one 8192-pair block arrives every 3413 µs. Check for increasing drops if the mean approaches that interval.

The sample clock advances over queue drops, excluded gain transitions and missing blocks confirmed by both sequence and sample counters. An unknown USB gap, invalid or short block, restart or OTA pause starts a new clock. Neither case lets a partial message or cached address cross the break. OTA waits for pending work to retire before writing flash.

A two-minute outdoor check of 0.3.0 produced 24,535 validated frames without decoder drops. This does not establish sensitivity or sustained throughput.

### Fixed and shadow gain

In **Receiver → Receiver gain**, select one of the 22 V3 steps from 0.9 through 40.2 dB listed in `receiver.gains_tenth_db`. Zero is not selectable because it can also mean unknown gain. Select **Fixed** for no measurements or **Fixed with monitoring** for recommendations at the selected gain. Gain changes keep USB capture and Beast connected. The decoder skips uncertain blocks and six consecutive matching blocks. A rejected, failed or unconfirmed write forces a new stream. Check `receiver.gain_changes`, `excluded_blocks`, `gain_faults` and `last_gain_ms` (request to first eligible block). Reapplying the same settings does not interrupt reception. **Save** sets the mode and requested gain now and after a restart. **Discard** cancels local edits. The same controls apply to **Decoder** and **Network → Beast output**. Without saved settings the receiver starts at 40.2 dB with monitoring.

Send `POST /api/gain` with `{"gain_tenth_db":386,"shadow_enabled":true}`. Success means the settings were accepted. Check **Receiver** or `/api/info` for `receiver.state` equal to `streaming` and `gain_tenth_db` equal to `requested_tenth_db` before measuring. Actual gain is null while waiting for settled samples. With monitoring off the shadow data and rolling rates are unavailable. Boot totals continue in either mode.

In fixed mode with monitoring on, **Receiver** shows the last [policy decision](AUTOGAIN-TDS.md#3-measurement-and-policy) and the adjacent tuner step it would select. No decision changes the tuner. Each observation uses 21,429 windows of 56 sample pairs (500.01 ms). The noise estimate uses the median window mean magnitude in 64-unit bins relative to 65,535. It includes traffic. Clipping counts pairs with at least one component at 0 or 255. Neither measurement is calibrated RF power.

The dashboard reads `receiver.decoder.shadow`. It is null until a complete interval and after signal discontinuities. A missing ladder makes the suggested step unavailable. Decisions, `positions_total` (DF17 airborne position broadcasts) and `clipped_total` (clipped pairs) accumulate over completed intervals of continuous input. Compare differences only within one continuous gain setting. Each interval contains 1,200,024 sample pairs. Traffic counts and rates cover the most recent 20 observations or fewer during startup. They use the duration of the whole blocks that completed those observations. The raw weak and strong counts still use Beast amplitude bytes ≤14 and ≥181. Do not compare these bins as calibrated RF levels between receivers. In a three-gain check, 3,456 matching broadcasts at 36.4 dB had median bytes of 172 on the P4 and 18 on the Pi.

After each full minute, `low_margin_minute` counts DF17 broadcasts with a payload amplitude no more than six times the median magnitude of their half-second interval (about 15.6 dB above that estimate). This experimental threshold follows the local noise estimate. It does not measure true signal-to-noise ratio or identify the same messages across minutes. The `aircraft_minute` field counts distinct nonreserved DF17 addresses seen at least twice. It is absent before a complete minute and when the minute exceeds 128 distinct addresses. The position rate counts DF17 airborne position broadcasts (type codes 9–18 and 20–22), not map fixes. Meter time averages the measurement stage over 256 published blocks. Total decoder time includes it.

### Automatic gain (bench)

Connect the Blog V3 and select **Automatic** in **Receiver → Receiver gain**. Select **Save**. The equivalent request to `POST /api/gain` is `{"gain_tenth_db":364,"shadow_enabled":true,"automatic_enabled":true,"persist":true}`. An omitted automatic flag selects fixed mode. Automatic mode starts at 36.4 dB. In direct API requests, omit `persist` or use false for this boot only. Check `saved_gain` in the settings response. Neither trial results nor cooldowns persist. Reapplying it does not reset a trial. Select either fixed mode to stop it. Beast timestamps include the skipped samples. The isolated live write uses a 16 ms USB budget. The owner allows one second for confirmation before recovery.

The acquisition task evaluates 120 continuous half-second measurements at a time. It needs at least 100 DF17/18 broadcasts per minute. At least 90 noisy or loud intervals, 12 severe intervals, or 60 intervals with ≥0.1% clipped pairs permit a trial one step down. Two consecutive minutes with at least 114 quiet intervals, at most six noisy or loud intervals and no severe or ≥0.1% clipping intervals permit one step up. Reject an upward trial if 60 intervals reach that clipping threshold. Steps are 33.8, 36.4, 37.2, 38.6 and 40.2 dB. Each change starts a new measurement window without resetting the sample clock.

A trial must improve the DF17/18 rate by at least 5% in each of two minutes against the preceding baseline minute. Each minute must retain at least 90% of each baseline rate with at least 20 messages: DF17 airborne positions and low-margin DF17 broadcasts. With at least ten repeat aircraft in the baseline, it must retain at least 90% of that count too. An address overflow prevents a baseline trial or rejects a candidate. The first minute includes the measured interruption. A failed comparison returns to the stable gain. After a rejection the controller skips 30 minutes of trials; after acceptance it skips five. A disconnect cancels the trial and cooldown. Check `receiver.automatic` for the phase, stable and target gains, trial and reversion counts, and the last interruption in milliseconds. The thresholds are experimental. Changing traffic can affect the comparison.

### Beast TCP output

Beast includes replies from enabled **Decoder** experiments, including previously saved selections. Repairs use the standard long Mode S record with no repair flag. Mode A/C uses the two-byte type 1 record. Turn off experimental options to exclude those replies. They do not affect ordinary reception totals or automatic gain.

In **Network**, enter the Ultrafeeder IPv4 address and TCP input port (normally 30004). Set **Forward messages** and select **Save**. The receiver uses the destination and switch setting immediately and after restart. Forwarding waits for firmware confirmation, capture and a verified WiFi lease. Before starting, check that the server accepts Beast input and that another connector does not already supply the same stream. Turn off **Forward messages** and select **Save** to stop forwarding without disconnecting WiFi or stopping local decoding.

The `beast` object in the diagnostics and settings responses reports the live destination, current forwarding state, connection attempts and queue totals. Send a complete JSON object to `POST /api/beast`, for example `{"host":"192.0.2.10","port":30004,"enabled":false}`. Use a Boolean for `enabled`. An empty host is valid only with output off. Add `"persist":true` to save the destination and forwarding switch, or use false for temporary changes. Legacy requests without this field save the endpoint and clear any startup permission. Check `beast.saved` for the startup state. A null startup setting means storage could not be verified. Save again before restarting. Stop and save before downgrading: earlier firmware cannot revoke automatic startup for the same endpoint when you upgrade again.

**Diagnostics** shows records sent and lost since boot. Sent means local TCP accepted the complete record. Check readsb separately for reception and position updates. The sender retries while samples and a confirmed WiFi route are available. It discards records during outages and drops the oldest queued records after one second or when the 512-record queue fills. Loss of sample timing closes the old stream. A TCP reconnect alone does not reset sample time.

### Bench results for 0.2.0 (`c233a07`)

The P4 confirmed the OTA image in `ota_1` with 0.1.0 in `ota_0`. The attached V3 started automatically. The first 30-second measurement averaged 2,399,979 pairs/s. After one physical unplug the device reported `waiting`, zero pairs/s and one disconnect. After reinsertion it started stream 2 without rebooting and averaged 2,400,018 pairs/s over 30 seconds. The idle and reconnect monitor reported no failed HTTP requests. Free internal heap was 296,239 bytes in both streaming snapshots.

One USB error appeared across the unplug interval. Invalid blocks increased from one after boot to three after restart. The counters include rejected setup blocks; the precise cause was not isolated. No gaps, overruns, short blocks or retries were reported at the restart check. Monitoring did not cover the first unplug instant, so the two-second stop limit is unverified. Testing stopped after one cycle. Additional cycles, rapid reinsertion, long-term heap stability and boot without the V3 remain unverified on hardware.

## Initial installation requires separate approval

The original table has only a factory app at `0x110000`. Do not upload or write this app to that layout. Before replacing it, verify the board revision, 16 MiB flash and C5 version. Save and verify a full flash backup and a restore procedure. The original stock application is no longer on the board.

Use a wired installation with the generated `firmware/build/flasher_args.json` as the source of offsets. Install the matching bootloader, table, blank OTA data and first app together. Start with clean management NVS and an empty second slot after backup. Do not reuse data from the original partition layout. The build allocates 6 MiB each at `0x230000` and `0x830000`. The reserved space before the slots has no recovery image. Recovery from two unusable slots requires wired access.

## Watchdog and forwarding diagnosis

Build with frame pointers enabled. If an existing local sdkconfig selects no backtrace, select **Use CPU Frame Pointer register** in ESP-IDF menuconfig and set the bootloader log level to Warning. Keep the ELF file for each deployed image. Its SHA-256 must match the crash record, not necessarily the current firmware.

After an unexpected reset, check `GET /api/info`. The top-level `reset_reason` describes this boot. Code 5 is the interrupt watchdog. `last_crash` is null until a trace is available. It reports the last captured reset code, image digest, first core printed by ESP-IDF and up to 16 program counters per core. The panic printer writes retained RAM. The next boot saves the record in NVS. If `persisted` is false, copy the report before another restart. A hard reset, power failure, early startup failure or rollback to older firmware can prevent capture. A previous report can remain in NVS. Do not assume it describes the latest restart.

In the ESP-IDF environment, run `riscv32-esp-elf-addr2line -pfiaC -e firmware/build/adsb_p4.elf ADDRESS...` with the matching ELF and each core's addresses. Check the first core and its peer for a blocked interrupt or lock owner.

Compare successive snapshots of `station_disconnects`, `station_last_reason` and `lease_generation` with `beast.last_exit`, `exit_errno` and `exit_uptime_s`. The exit records the last stream boundary, not a failed connection attempt. A lease change can occur without a radio disconnect. A session change includes deliberate configuration and capture stops. The five `lost_*` fields count records rejected without a usable session, expired after one second, evicted for capacity, discarded on session retirement or abandoned during transmission. Their sum is `lost`. Counters reset at boot.

### Progress supervision

The supervisor samples local progress every 250 ms after HTTP startup. These limits apply to the confirmed application. A fatal local fault during a trial requests rollback instead.

| Observation | Action |
|---|---|
| No first USB block for 5 seconds, or a 1-second gap during capture | The USB owner retries capture. |
| Supported SDR attached without usable blocks for 30 seconds | The P4 restarts. Stream retries do not extend the deadline. |
| Pending decoder work without a returned block for 5 seconds | The P4 restarts. |
| No sender task progress for 10 seconds | The P4 restarts. Idle loops and connection retries count as progress. |
| Missing worker, incomplete installation or no USB owner progress for 30 seconds | The P4 restarts. USB safe mode preserves HTTP access. |
| No network manager progress or HTTP probe completion for 30 seconds | The P4 restarts. The HTTP probe deadline excludes firmware transfers. |

An absent SDR, quiet airspace and an unreachable server do not cause restarts. A deliberate capture pause suspends the capture and decoder checks. The watchdog covers a blocked supervisor. The update reservation prevents a policy restart during flash writes. A stuck update that exceeds 240 seconds falls back to the watchdog.

In `/api/info`, `health.state` reports `starting`, `waiting`, `running`, `degraded`, `recovering` or `recovery`. The last state means management only. Check `reason` for the affected service. Compare `sample_age_s`, `decode_age_s` and `send_age_s` to locate a stall. A null age means no event since boot. The send age measures local TCP acceptance, not delivery to readsb.

Check `last_restart_reason` for a manual or supervisor restart. For other resets, use `reset_reason` and `last_crash`. The retained counters `automatic_restarts` and `failure_streak` do not survive power loss. The streak clears after 61 seconds of healthy local operation outside recovery.

## Network and diagnostics

1. Join `ADSB-P4-XXXX` with Panda's default hotspot password `987654321`. Open `http://192.168.254.1/` if the portal does not appear.
2. Set the device name and hostname. Select a 5 GHz network or enter the SSID. Enter its password and select **Connect**.
3. Join the same network. Open `http://<hostname>.local/` or use the DHCP lease address. Confirm the network within 180 seconds. The device retains the previous record until confirmation. If DHCP fails, rejoin the setup hotspot after 30 seconds. A saved station reopens setup after 60 seconds offline.
4. Set `HOST` to the hostname or IP address. Run `curl -fsS http://$HOST/api/info` and `curl -fsS http://$HOST/api/metrics`. Check the C5 version, address, channel, memory and slot. Restart to check persistence. `/api/state` and `/api/settings` return live state and public configuration. Passwords are write-only.

## SD card history

Insert a FAT32 card with the receiver powered off. A confirmed build starts recording automatically outside recovery. Open **Overview → Message history** to compare the last 15, 60 or 360 intervals. Each bar shows the average Mode S message rate for one recorded interval. A gap is not a zero. Expand **Interval details** to check timestamps and events. For a full export, open **Diagnostics → SD card history**, select **Download history (CSV)** and keep Diagnostics open until the download finishes. The file lists oldest records first. A missing card or a storage error does not require a restart to continue reception. Check the card with the power off and restart to resume logging.

The receiver reserves `ADSB.HST` (5,530,112 bytes). It never formats the card. Keep 10% of the volume free in addition to the file. Back up and rename a conflicting or incomplete file with the receiver off. The receiver writes one startup record, then one 128-byte record per minute (180 KiB/day of payload, plus filesystem writes). After 43,200 entries it replaces the oldest record. Frequent reboots shorten the nominal 30 days. Each write includes a checksum and a sync. Power loss can still damage a sector or the filesystem. Check for skipped records and sequence gaps after a restart.

Read `history` in `GET /api/info` for state, first and last sequence numbers (zero when empty) and the count of invalid slots at startup. Use `GET /api/history.csv?first=1&last=60` with a retained inclusive range of 1–60 entries. Pin the last sequence and advance the first by 60 per request. HTTP 409 means the range is no longer available. Reload the bounds before retrying. The browser reads from a 5.27 MiB PSRAM copy, not from the card.

- Order by `seq`. Network time uses SNTP at `pool.ntp.org`. Until synchronization, `utc_s` is zero. Use `boot_id` and `uptime_s` instead. A clock change does not affect Beast timing.
- Use `interval_s` for rates. Columns from `blocks` through `gain_faults` count changes since the previous sample or boot. Compare frames, sent and lost with decoder drops, USB errors and Wi-Fi disconnects. Sampling is not simultaneous. A short outage may appear only in the counters. No raw data or aircraft messages are stored.
- Other columns are snapshots. `reset` is the ESP-IDF reset reason. For `restart` (previous restart) and `health` (current problem), codes 0–8 mean none, capture, decoder, sender, network, HTTP, USB disabled, unsupported radio and manual. Radio codes 0–4 mean starting, absent, attached, unsupported and disabled. Wi-Fi and Beast flags indicate active connections. RSSI is zero offline. Gain is in tenths of a dB. Decoder mean time covers the latest measured window. Peak time and minimum internal heap (bytes) cover this boot.

**Hardware checks pending:** Repeat the [Q5-SD comparison](TDS.md#7-qualification-and-release-decisions) with no card, first creation, full history reload, normal logging and a full export. Compare USB gaps, decoder drops, feed losses, reconnection time and memory under the same input. Verify reboot history with and without network time. Use a spare card for interrupted initialization and power-loss tests. Check that a name conflict, low space and write faults do not disrupt reception. The [earlier benchmark](SPIKE-RESULTS.md) did not qualify this firmware.

## HTTP updates and recovery

Before deployment, turn on **Network → Forward messages** and select **Save**. After a restart, check `/api/info` for the reset cause and receiver progress. When aircraft traffic is present, verify fresh messages at Ultrafeeder.

If the main interface fails, open `http://<hostname>.local/recovery` or use the receiver’s DHCP address. Upload a known working application `.bin` and keep the page open through confirmation.

Select **Restart receiver** on the Diagnostics or recovery page. The HTTP equivalent is an empty `POST /api/restart`. A successful response schedules a restart after one second. Check for a different `boot_id` in `/api/info`. If the page cannot confirm the restart, check the current DHCP address before trying again. Complete any pending network or firmware change first.

### Bench checks

Use two builds with distinct ELF hashes. On the Firmware page, select only the application `.bin`. Keep the page open during restart. Alternatively, install curl and jq and run `./tools/ota.sh "$HOST" firmware/build/adsb_p4.bin`. Both clients check the new slot and ELF digest. The device requires a healthy station for at least 30 seconds. Confirmation also requires responsive management, initialized workers and a verified receiver state. A supported SDR must deliver samples that the decoder processes. A verified wait for an absent SDR is valid. Unsupported hardware and USB safe mode prevent confirmation. Confirmation must arrive within 180 seconds of boot. Verify `valid: true` and the expected digest in `/api/info`.

To test a missed confirmation on an approved bench, send `curl -f -H 'OTA-Type: ota_fw' --data-binary @firmware/build/adsb_p4.bin "http://$HOST/ota"` without an uploader running. Check that the original slot and digest return after the deadline and reboot. Manual restore invalidates the current build. Starting another upload can overwrite the previous image, even if that upload fails.

`/recovery` serves the standalone upload page. Three consecutive panic, watchdog or automatic fault restarts select it at `/` on a confirmed build. The page uses the same radio, storage and HTTP service. It cannot repair a broken C5 or a failure before the web server starts.

Hardware evidence is still required for captive DNS, scanning, handover between bands, failed credential changes, DHCP loss, boot loops, watchdog reset, manual rollback, interrupted transfer and power interruption. Confirm remote access after each test before unattended use.

### Q5 bench procedure (hardware checks pending)

Local checks cover the firmware build, simulated task deadlines, boot and HTTP handler decisions, and browser responses. They do not prove that physical resets, the C5 or the dongle recover.

Use an approved bench unit and an isolated Beast listener. Keep a known working application image and its ELF digest available. Save the listener destination with startup forwarding enabled. Do not connect duplicate feeds to the live server.

Before and after each check, record the slot, digest, boot ID, reset cause, health, decoder counters and Beast counters. Verify HTTP access and fresh Beast records at the listener with a known active signal. Record the time to recovery. Do not count buffered records as recovery.

1. Interrupt the test access point, DHCP and listener separately. Restore each service. Verify that capture continues and forwarding resumes without a reboot.
2. Remove the SDR during capture. Verify that HTTP remains available. Reconnect the SDR and check for a new stream.
3. Boot without the SDR. Check for `waiting`. Attach the SDR and verify capture and forwarding.
4. Use a temporary bench build for fault injection only. Never add a fault endpoint to deployed firmware. After confirmation, suspend the decoder with pending work. Repeat separately with the sender. Check each restart cause and the saved feed.
5. Block the supervisor in a separate bench run. Verify a watchdog reset. Check whether a restart also resets the dongle.
6. Interrupt power during normal operation. Restore power and verify startup forwarding and HTTP access.
7. Interrupt an HTTP upload before completion. Verify that the current image resumes capture. Repeat the missed-confirmation check above. Verify a return to the previous slot and digest.
8. Force three consecutive early faults on a confirmed bench build. Check that the recovery page opens without capture. Install the known working image through `/recovery` without a USB cable. Verify confirmation and the saved feed.
9. Remove all fault injection. Run the deployment build for 72 hours. Investigate resets, unexplained drops, sustained memory loss and gaps in delivery.
10. Compare positions, range and local message rates against the Pi before Beast reduction. Use comparable reception periods. Complete [Q6 and Q7](TDS.md#7-qualification-and-release-decisions) before retiring the Pi.
