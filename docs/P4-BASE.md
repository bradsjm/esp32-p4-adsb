# P4 management firmware 0.1.0

This bench build runs without an SDR. It replaces the receiver probe while installed. It does not decode messages or feed Ultrafeeder. HTTP, settings and firmware uploads have no authentication. Use a trusted LAN.

## Build

Install Bun, Node.js 22.12 or later and Docker. Run `./tools/build.sh` from the project root. It builds the embedded UI and `firmware/build/adsb_p4.bin` for the Waveshare ESP32-P4-NANO-WIFI6-DB. The build uses ESP-IDF 5.5.4 with ESP-Hosted 2.12.9, C5 firmware 2.12.9, esp_wifi_remote 1.6.5 and SDIO at 25 MHz. It does not update the C5.

## Initial installation requires separate approval

The original table has only a factory app at `0x110000`. Do not upload or write this app to that layout. Before replacing it, verify the board revision, 16 MiB flash and C5 version. Save and verify a full flash backup and a restore procedure. The original stock application is no longer on the board.

Use a wired installation with the generated `firmware/build/flasher_args.json` as the source of offsets. Install the matching bootloader, table, blank OTA data and first app together. Start with clean management NVS and an empty second slot after backup. Do not reuse data from the original partition layout. The build allocates 6 MiB each at `0x230000` and `0x830000`. The reserved space before the slots has no recovery image. Recovery from two unusable slots requires wired access.

## Network and diagnostics

1. Join `ADSB-P4-XXXX` with Panda's default hotspot password `987654321`. Open `http://192.168.254.1/` if the portal does not appear.
2. Set the device name and hostname. Select a 5 GHz network or enter the SSID. Enter its password and select **Connect**.
3. Join the same network. Open `http://<hostname>.local/` or use the DHCP lease address. Confirm the network within 180 seconds. The device retains the previous record until confirmation. If DHCP fails, rejoin the setup hotspot after 30 seconds. A saved station reopens setup after 60 seconds offline.
4. Set `HOST` to the hostname or IP address. Run `curl -fsS http://$HOST/api/info` and `curl -fsS http://$HOST/api/metrics`. Check the C5 version, address, channel, memory and slot. Restart to check persistence. `/api/state` and `/api/settings` return live state and public configuration. Passwords are write-only.

## Test updates on the bench

Use two builds with distinct ELF hashes. On the Firmware page, select only the application `.bin`. Keep the page open during restart. Alternatively, install curl and jq and run `./tools/ota.sh "$HOST" firmware/build/adsb_p4.bin`. Both clients check the new slot and ELF digest. The device requires a healthy station for at least 30 seconds. Confirmation must arrive within 180 seconds of boot. Verify `valid: true` and the expected digest in `/api/info`.

To test a missed confirmation on an approved bench, send `curl -f -H 'OTA-Type: ota_fw' --data-binary @firmware/build/adsb_p4.bin "http://$HOST/ota"` without an uploader running. Check that the original slot and digest return after the deadline and reboot. Manual restore invalidates the current build. Starting another upload can overwrite the previous image, even if that upload fails.

`/recovery` serves the standalone upload page. Three consecutive panic or watchdog resets select it at `/` on a confirmed build. The page uses the same radio, storage and HTTP service. It cannot repair a broken C5 or a failure before the web server starts.

Hardware evidence is still required for captive DNS, scanning, handover between bands, failed credential changes, DHCP loss, boot loops, watchdog reset, manual rollback, interrupted transfer and power interruption. Confirm remote access after each test before unattended use.
