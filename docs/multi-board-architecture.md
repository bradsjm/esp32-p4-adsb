# Multi-board architecture

This document defines one integrated design for three builds in this
repository. The three builds share one application. They differ only in
network transport, board configuration, and application identity.

The target boards are Waveshare ESP32-P4 boards with an ESP32-C5
coprocessor, an ESP32-C6 coprocessor, or wired Ethernet and no radio.
The current hardware is the Waveshare ESP32-P4-NANO-WIFI6-DB only. All
other configurations in this document are experimental. No other board
has hardware test evidence.

## 1. Support policy

Use these support states in code, documentation, and release notes:

- **Supported.** The configuration runs on hardware that the maintainer
  owns and tests. At the time of this design, only one configuration has
  this state: `adsb_p4` on the Waveshare ESP32-P4-NANO-WIFI6-DB.
- **Experimental.** The configuration builds from the same tree and has
  a documented design. The maintainer has not tested it on hardware.
  Experimental configurations carry no compatibility claim.
- **Not supported.** The configuration cannot meet the product
  requirement. Do not add a build for it.

An experimental configuration becomes supported only after the
qualification steps in Section 10 pass on that exact board revision.
A build that compiles is not a supported configuration.

Published wiring is not physical verification. The generated
configuration must stay inside the ESP-IDF 5.5.4 ESP32-P4 revision
range (3.1 to 3.99) until a board proves a wider range on hardware.
A board with older silicon revision cannot use these images. Do not
infer compatibility from flash capacity, a matching radio, or an
RJ45 socket. Withhold installation claims for any unresolved board
revision, slave version, SD power circuit, or USB power path.

## 2. Design rules

1. Keep one source tree for all builds. Do not fork the application per
   board.
2. Build one image per transport group. ESP-Hosted compiles the slave
   chip identity into the host image and aborts on a mismatch
   (`firmware/managed_components/espressif__esp_hosted/host/drivers/transport/transport_drv.c`).
   One stock image cannot serve a C5 board and a C6 board.
3. Select transport at build time. Do not add runtime transport
   switching, a backend registry, or function-pointer dispatch.
4. Keep the network contract identical for all consumers. The feed,
   the boot supervisor, and the web interface call `network_lease()`,
   `network_healthy()`, and `network_status()` on every build.
5. Keep `settings_t` and its NVS namespace unchanged
   (`firmware/main/system/settings.h`). A saved configuration must load
   on every build without migration.
6. Give each build a distinct application project name. Reject an
   image with a different project name during OTA upload and during
   manual rollback (`firmware/main/web/ota.c`).
7. Do not change decoder, RTL-SDR acquisition, Beast output, or history
   recording behavior for a board port.

## 3. Build profiles

Select exactly one profile in `tools/build.sh`. Reject an unknown
profile. Keep separate generated SDKconfig and build directories per
profile, so a profile build cannot contaminate the default build.
Preserve the default artifact path `firmware/build/adsb_p4.bin` for the
C5 profile.

| Profile | Project name | Transport | Coprocessor config | Status |
|---|---|---|---|---|
| `c5` | `adsb_p4` | Wi-Fi, dual-band | `CONFIG_SLAVE_IDF_TARGET_ESP32C5`, P4X C5 board pins | Supported on NANO-WIFI6-DB only |
| `c6` | `adsb_p4_ev_c6` (proposed) | Wi-Fi, 2.4 GHz | `CONFIG_SLAVE_IDF_TARGET_ESP32C6`, Function-EV board pins | Experimental |
| `eth` | `adsb_p4_eth` | Wired Ethernet | No coprocessor. Internal EMAC + IP101 PHY | Experimental |

Move the transport lines out of `firmware/sdkconfig.defaults` into
per-profile fragments. Keep shared settings (flash mode, PSRAM, CPU
frequency, rollback, watchdog) in the common defaults.

The following items do not create a new variation:

- Flash size, 16 MB or 32 MB. All partition offsets stay below 16 MB
  (`firmware/partitions.csv`), so one image serves both sizes. Set the
  flash size per board in the flasher manifest.
- USB connector type, USB-A jumper position, antenna type, and display
  or camera population. These are hardware items.
- Board population. A board with both a radio and an RJ45 jack runs the
  Wi-Fi image by default. Treat Ethernet use of that board as an
  unverified assumption until Step 1 confirms the RMII wiring for the
  exact board revision. Reuse of the Ethernet image is conditional on
  that confirmation and on qualification (Section 1).

## 4. Board matrix

The USB columns list only the documented OTG host connector. Type-C
ports serve power and programming on every board (UART bridge or
native USB device). Do not use a Type-C port as the dongle host path.
A board needs a USB-A port, or an adapter cable for the MX1.25 4-pin
breakout, before the RTL-SDR Blog V3 can connect.

| Board | Transport hardware | Flash | USB host connector | Profile | State |
|---|---|---|---|---|---|
| ESP32-P4-NANO-WIFI6-DB | ESP32-C5-MINI-1U, RJ45 also fitted | 16 MB | USB-A | `c5` | **Supported** (current hardware) |
| ESP32-P4-WIFI6-DB | ESP32-C5 module | 32 MB | MX1.25 breakout, no USB-A | `c5` | Experimental |
| ESP32-P4-NANO | ESP32-C6-MINI-1, RJ45 fitted | 16 MB | USB-A | `c6` | Experimental |
| ESP32-P4-WIFI6 | ESP32-C6-MINI-1 | 32 MB | MX1.25 breakout, no USB-A | `c6` | Experimental |
| ESP32-P4-WIFI6-DEV-KIT | ESP32-C6, RJ45 fitted | 16 MB | USB-A behind a HOST jumper | `c6` | Experimental |
| ESP32-P4-WIFI6-POE-ETH | ESP32-C6-MINI-1U-H8, RJ45 + PoE | 32 MB | USB-A | `c6` | Experimental |
| ESP32-P4-Module-DEV-KIT | ESP32-C6 on P4-Module, RJ45 fitted | 16 MB | USB-A behind a HOST jumper | `c6` | Experimental |
| ESP32-P4-ETH / POE-ETH | None, RJ45 + PoE header | 32 MB | MX1.25 breakout, no USB-A | `eth` | Experimental |
| ESP32-P4-Core-DEV-KIT | None, no Ethernet | 32 MB | MX1.25 breakout | None | Not supported |
| ESP32-P4-Pico | None, no Ethernet | 32 MB | 4-pin breakout | None | Not supported |

Group by coprocessor, not by board name. The ESP32-P4-NANO carries a
C6. The ESP32-P4-NANO-WIFI6-DB carries a C5.

The two not-supported boards have neither a coprocessor nor an Ethernet
port. They have no LAN path for the web interface, Beast output, or OTA.
Do not add a build for them.

Board references: [Core-DEV-KIT](https://docs.waveshare.com/ESP32-P4-Core-DEV-KIT),
[Pico](https://docs.waveshare.com/ESP32-P4-Pico),
[WIFI6-DB](https://docs.waveshare.com/ESP32-P4-WIFI6-DB),
[NANO-WIFI6-DB](https://docs.waveshare.com/ESP32-P4-NANO-WIFI6-DB),
[NANO](https://docs.waveshare.com/ESP32-P4-NANO),
[WIFI6](https://docs.waveshare.com/ESP32-P4-WIFI6),
[WIFI6-DEV-KIT](https://docs.waveshare.com/ESP32-P4-WIFI6-DEV-KIT),
[WIFI6-POE-ETH](https://docs.waveshare.com/ESP32-P4-WIFI6-POE-ETH),
[Module-DEV-KIT](https://docs.waveshare.com/ESP32-P4-Module-DEV-KIT),
[ETH](https://docs.waveshare.com/ESP32-P4-ETH).

## 5. Transport pin maps

Mark each mapping as verified or assumed. Verified means a generated
SDKconfig, a BSP pin table, or board documentation states the pins.
Assumed means the standard Waveshare pattern suggests the pins.
Confirm each assumed mapping against the schematic or BSP in Step 1.
Do not reuse an image on a board until the relevant check passes.

- **C5 and C6 Wi-Fi boards.** SDIO slot 1: CLK GPIO18, CMD GPIO19,
  D0-D3 GPIO14-17, slave reset GPIO54. Documented in board pin tables
  for both DB boards and the Module-DEV-KIT and in espp BSP tables for
  the WIFI6-DEV-KIT and WIFI6-POE-ETH. Matches the generated
  `firmware/sdkconfig` on the current board. Assumed for the NANO and
  WIFI6 until the exact schematic confirms the data pins and reset
  GPIO. Other board selections (ESP32-P4-C6 Core Board, ESP32-P4-EYE,
  custom wiring) need a separate qualified profile with explicit pins.
- **Ethernet boards.** P4 internal EMAC with an IP101GRI RMII PHY:
  REF_CLK GPIO50, TX_EN GPIO49, TXD0/TXD1 GPIO34/GPIO35, CRS_DV GPIO28,
  RXD0/RXD1 GPIO29/GPIO30, MDC GPIO31, MDIO GPIO52, PHY_RST GPIO51.
  Verified in espp BSP tables for the ESP32-P4-ETH and the
  WIFI6-POE-ETH (identical mapping stated). The NANO-WIFI6-DB
  documentation states the complete map, external 50 MHz clock, and
  PHY address 1. Assumed for the NANO, WIFI6-DEV-KIT, and
  Module-DEV-KIT, which also fit an RJ45 jack, until the exact
  schematic confirms each pin.
  Confirm the full pin map, PHY address, reference clock direction,
  and reset sequence per board revision.
- **TF card.** SDMMC slot 0 (CLK GPIO43, CMD GPIO44, D0-D3 GPIO39-42)
  with card power from GPIO45 and on-chip LDO channel 4, which matches
  `history_disk.c`. Verified in documentation for the NANO-WIFI6-DB
  and WIFI6-DB and in espp sdcard code for the ETH and NANO. Assumed
  for the remaining boards. Confirm slot width, power enable pin, and
  LDO channel per board. Treat a history mount failure as a
  qualification failure. Inspect slot teardown on the Ethernet build,
  where no Hosted slot 1 exists.

## 6. Network architecture

```text
app_main.c
  -> network_start()                     (one contract for all builds)
       -> shared core in network.c        lease generation, snapshots,
                                          heartbeat, health inputs
       -> network_wifi.c  (c5/c6 builds)  ESP-Hosted, station, setup AP,
                                          scan, staged join, captive DNS
       -> network_eth.c   (eth build)     EMAC + IP101, DHCP, mDNS hostname
  -> feed, boot supervisor, web           unchanged consumers
```

Keep `network.h` transport-neutral for the four shared lifecycle and
status operations only: `network_start()`, `network_status()`,
`network_lease()`, and `network_healthy()`. Declare Wi-Fi staging and
scanning (`network_stage()`, `network_join()`, `network_confirm()`,
`network_scan()`), the captive-DNS declarations, and Wi-Fi record
types in `network_wifi.h`. Declare the Ethernet identity operation
`network_save_identity()` in `network_eth.h`. Select the backend
source in `firmware/main/CMakeLists.txt` by profile. Caller trace:
only `web.c` calls scan, stage, join, confirm, and identity save. The
feed, boot supervisor, history, diagnostics, and OTA use lease, health,
and status only.

Shared invariants, on every build:

- A DHCP lease yields a fresh generation. Link loss or a lost address
  invalidates the generation immediately.
- `network_lease()` returns a generation only when the current lease
  matches it, so a stale session cannot send to a dead route.
- `network_healthy()` is nonblocking. Wi-Fi builds also require a
  reported coprocessor firmware version, because OTA trial readiness
  depends on it (`firmware/main/system/boot_policy.c`).
- The manager task keeps the heartbeat and `web_probe()` running even
  when no retry logic is active, so the supervisor sees progress.

### 6.1 Wi-Fi backend (C5 and C6)

- On C5, set `WIFI_BAND_MODE_AUTO` at one guarded site after Wi-Fi
  starts, including sessions without saved credentials. Do not change
  band when the AP starts or stops. Remove the three forced
  `WIFI_BAND_MODE_5G_ONLY` transitions in `network.c`.
- On C6, make no band-mode call. The slave has no 5 GHz support. The
  header documents `ESP_ERR_INVALID_ARG` for `5G_ONLY` and `AUTO`
  (`.../esp_wifi_remote/idf_v5.5/include/injected/esp_wifi.h`). Gate
  the call with `CONFIG_SLAVE_SOC_WIFI_SUPPORT_5G`.
- Remove the `primary <= 14` rejection in `refresh()` and the matching
  scan filter in `web.c`. Keep the live SSID, address, and DHCP checks.
- Request hotspot channel 1 for initial and recovery AP creation.
  An associated station may move the shared radio channel. Do not
  promise continuous hotspot access during saved-station retries.
- Keep the staged join exactly as-is otherwise: 30-second join limit,
  180-second confirmation deadline, confirmation only from the new
  station address, rollback to saved settings on timeout.
- Keep the current 25 MHz SDIO clock and buffer sizes on C6 until
  measurements justify a change.
- Document a verified ESP-Hosted 2.12.9 slave firmware as the
  qualification baseline. Keep version-mismatch warnings. Do not add a
  hard version abort, and do not claim the host build verifies the
  attached slave. Factory C6 slave firmware can be old (v0.0.6 on the
  Espressif Function-EV-Board). Note the serial upgrade path.

Resulting behavior:

| Scenario | C5 (`AUTO`) | C6 (native 2.4 GHz) |
|---|---|---|
| Same SSID on both bands | Accepts either association | Uses 2.4 GHz |
| 2.4 GHz-only network | Joins | Joins |
| 5 GHz-only network | Joins | Cannot join. Restores saved settings on timeout |
| Hidden SSID | Manual entry joins without a scan row | Same |
| Wrong password / AP absent | Existing rollback and retry | Same |

### 6.2 Ethernet backend

- Set `configured` true by build profile, independent of cable state
  or saved Wi-Fi credentials. Publish an IP only after a valid DHCP
  lease.
- Derive the default hostname from the Ethernet MAC with the existing
  naming convention. Set the netif hostname before DHCP starts and
  advertise it through mDNS. Document the DHCP lease list and serial
  output as discovery alternatives.
- With no cable or no DHCP server, start the receiver and management
  services without blocking. Report offline and keep retrying through
  the driver.
- Save identity in one request through `network_save_identity()`
  (`network/network_eth.h`). Accept exactly one `name` and one
  `hostname`. Reject credentials, `confirm`, `persist`, duplicates,
  or extra fields. Confirm from the current verified Ethernet address
  and persist before the response. Apply the hostname on restart.
  Do not publish a stage, schedule a reconnect, or keep a pending
  transaction. `web.c` branches on transport for this endpoint.
- In recovery mode, use the same Ethernet backend. Without DHCP,
  network recovery is unavailable. Document a DHCP-capable maintenance
  network and wired USB recovery. Do not add static addressing or a
  fallback AP.
- Do not register the scan route in `web.c`. `network_scan()` exists
  only in the Wi-Fi backend. Branch the settings parser on transport.
  Accept only name and hostname fields on Ethernet. Reject a request
  that carries an SSID or a password on Ethernet.
- PoE is a hardware power option. Add no application state for PoE
  unless a board requires software-controlled power.

## 7. Diagnostics and user interface

Add `transport` (`"wifi"` or `"ethernet"`) and `coprocessor_target` to
management responses (`firmware/main/system/diagnostics.c`). The
interface branches on `transport` only. Do not infer transport from an
empty SSID or a missing coprocessor version.

- Wi-Fi builds: `coprocessor_target` from the build-time slave target
  string, nullable `coprocessor_version` from the reported slave
  firmware, legacy `c5` string on C5 and null on C6, plus channel and
  RSSI when associated.
- Ethernet builds: Ethernet MAC, link state, hostname, and address.
  Null coprocessor fields, `c5`, channel, and RSSI. `ap` false and
  `stage` zero. Do not report Ethernet disconnects as Wi-Fi reason
  codes.
- Scan rows carry numeric `channel`. The picker shows the observed
  band and channel as information. Selection fills the SSID only. The
  radio band stays automatic. Keep manual SSID entry.
- On Ethernet, skip the Wi-Fi setup wizard and picker. Keep identity,
  receiver, feed, diagnostics, and OTA screens. Use band-neutral
  labels such as "Wi-Fi network" on Wi-Fi builds.

## 8. OTA and installation safety

1. Keep `project(adsb_p4)` for the C5 profile (`firmware/CMakeLists.txt`)
   so existing C5 devices keep a working upgrade path.
2. Name the C6 and Ethernet projects distinctly. Derive the project
   name and the profile configuration from the same profile selection
   in the build.
3. Check the exact project name in OTA upload validation and in the
   previous-slot (manual rollback) validation in `ota.c`. Reject a
   mismatch before acquisition pause and before any flash operation.
4. Install a new profile on a board only with that profile's complete
   wired flash manifest. Never flash one profile's application alone
   onto a factory board, and never OTA a different profile's image
   onto a board. A wrong-slave image cannot handshake and needs wired
   recovery.
5. Keep the two-slot partition layout (`firmware/partitions.csv`) for
   all profiles while every partition fits and the generated manifests
   agree. Extra flash capacity does not justify a partition migration.

## 9. Experimental configurations

Experimental means all of the following:

- The profile builds in CI from the same tree, or the release notes
  state that it does not.
- Documentation lists the known unverified items for that profile.
- Release notes and download pages mark the artifact experimental.
- No support claim, compatibility claim, or tested-board claim attaches
  to it.

Known unverified items at design time:

- C6 profile: exact board revisions, SDIO pins on the NANO and WIFI6,
  factory slave firmware versions, APSTA channel migration, scan
  duration on 2.4 GHz, and reconnect behavior.
- Ethernet profile: PHY address and clock direction, link negotiation,
  DHCP behavior with no cable, SDMMC slot 0 teardown, and dongle power
  through the MX1.25 breakout on the ESP32-P4-ETH.
- Dual-transport boards in Ethernet mode: full RMII pin map on the NANO,
  WIFI6-DEV-KIT, and Module-DEV-KIT.
- C5 profile on ESP32-P4-WIFI6-DB: MX breakout dongle cabling and power.
- All profiles except the current board: USB dongle power, TF power
  enable GPIO, and thermal behavior in the target enclosure.

## 10. Implementation and qualification order

| Step | Action | Verification | Rollback |
|---|---|---|---|
| 1 | Confirm each board revision, schematic pins, flash, PSRAM, USB path, and coprocessor or PHY version | Generated SDKconfig matches the schematic | Withhold the profile |
| 2 | Add profiles, fragments, and project names as one change | Build C5, C6, Ethernet in alternating order. Inspect descriptors and manifests. Reject cross-profile OTA and rollback | Remove unpublished profiles. Keep C5 identity |
| 3 | Apply the Wi-Fi band policy of Section 6.1 | Run the association matrix in Section 6.1. Also run staged expiry and recovery | Restore the prior C5 implementation. Withhold C6 |
| 4 | Split backends. Add the Ethernet backend of Section 6.2 | No-cable and no-DHCP startup, link flap, same-address reconnect, heartbeat, OTA health | Restore the existing Wi-Fi implementation |
| 5 | Update diagnostics, UI, and README | Prototype mixed-band, duplicate, empty, and failed scans. Check Ethernet first boot and identity save | Restore the matching host/UI pair |
| 6 | Qualify each experimental board on hardware, with device approval | Cold boot, scan and reconnect time, SDIO errors, heap, and Beast continuity. Receiver drops, OTA trial and rollback under load | Wired-install the last qualified same-board image |

Promote a configuration from experimental to supported only after
Step 6 passes on that board revision. Record the board revision, the
build profile, and the measurements in the release notes.

Software verification record (no device attached):

- All three profiles build in alternating order. Descriptors,
  manifests, generated pins, and partition offsets match each
  profile. The C5 artifact path is unchanged.
- A host harness against the production OTA code rejects mismatched
  project names before acquisition pause, flash begin, write, boot
  selection, rollback pause, or slot invalidation.
- A host harness against the production network code accepts a
  2.4 GHz association, preserves the saved record after an expired
  failed join, persists only on confirmation from the new address,
  and revokes the lease immediately on link loss.
- Isolated Chromium checks with mocked responses cover the Wi-Fi
  setup flows and the Ethernet identity flow.

Physical qualification remains pending for every configuration,
including the new behavior on the current board. No board was
accessed during software verification.

## 11. Non-goals and rejected alternatives

Non-goals:

- Bluetooth, Thread, or Zigbee on the C6.
- Slave firmware build or flash automation.
- Simultaneous Wi-Fi and Ethernet failover.
- Static IP addressing on the Ethernet profile.
- Decoder, Beast protocol, or RTL-SDR algorithm changes.

Rejected alternatives:

- **Runtime coprocessor probing.** The transport already verifies the
  slave identity at handshake and aborts on mismatch. An extra RPC
  adds a startup failure path and cannot make one image portable.
- **Try 5 GHz, then fall back to 2.4 GHz.** This adds deadlines, radio
  restarts, and divergent staged-versus-saved behavior. No requirement
  demands a guaranteed band.
- **Persisted band preference or BSSID pinning.** This needs a settings
  schema migration. SSID selection with automatic band choice meets
  the stated requirement to support 2.4 GHz.
- **Large C6 performance buffers.** Espressif's C6 buffer set targets
  multi-megabit throughput tests. This receiver needs Beast, UI, and
  OTA traffic only.
- **One ESP32-P4-NANO-WIFI6-DB Ethernet exception (conditional).**
  Board documentation states the complete RMII map, external clock,
  and PHY address 1 on the current board. No extra variation is
  needed: the same `eth` image serves the board after qualification,
  like every other dual-transport board, once its schematic confirms
  the map. The maintainer owns this board, so Ethernet mode remains
  experimental until physical qualification passes.
