# ADS-B receiver for Ultrafeeder

Use a Waveshare ESP32-P4-NANO-WIFI6-DB and an RTL-SDR Blog V3 to receive aircraft broadcasts at 1090 MHz. The P4 decodes the radio signal and sends Mode S and ADS-B messages over Wi-Fi. [Ultrafeeder](https://github.com/sdr-enthusiasts/docker-adsb-ultrafeeder) runs on a separate host and displays aircraft on its map.

```text
1090 MHz antenna → RTL-SDR Blog V3 → P4 USB-A → Wi-Fi → Ultrafeeder
                                             Beast over TCP → port 30004
```

**The P4 opens the connection.** Enter the Ultrafeeder host's IPv4 address on the P4. You do not need a USB receiver on the Ultrafeeder host or a connector that polls the P4. Port `30004` is a Beast input. Port `30005` is an output.

If the receiver already runs this firmware, skip [first installation](#2-install-the-firmware). If Ultrafeeder already accepts Beast connections from your LAN, go to [Wi-Fi setup](#3-connect-the-receiver-to-wi-fi) or [Beast output](#4-send-messages-to-ultrafeeder).

## 1. Prepare Ultrafeeder

Use a stable LAN address for the Docker host. A DHCP reservation works well. This guide uses `192.168.1.50` as an example. Replace it with your host's address throughout. The receiver must be able to reach that address from its **Wi-Fi** network. The radio joins 2.4 GHz or 5 GHz automatically.

### Existing Ultrafeeder installation

For Docker bridge networking, add this entry to the existing `ports:` list under the Ultrafeeder service. Keep the existing map port, volumes and feed settings.

```yaml
ports:
  - "192.168.1.50:30004:30004/tcp"
```

- If the port is already published on the LAN, do not add it again.
- With `network_mode: host`, omit the port mapping. Ultrafeeder listens on the host directly.
- If you changed `READSB_NET_BEAST_INPUT_PORT`, use a configured input port on the container side. The P4 uses the host port. For example, `192.168.1.50:31004:30004/tcp` means the P4 sends to `31004`.
- If the P4 replaces the host's USB dongle, disconnect the old dongle. Then remove its `READSB_DEVICE_TYPE` setting and USB mapping. Keep both settings if the dongle is still in use.

### New Ultrafeeder installation

For a local map, save this as `compose.yaml` in a new directory on the Docker host. Set your local time zone and replace the example IP address, latitude, longitude and antenna altitude above sea level. Use the antenna location, not the Docker host's location.

```yaml
services:
  ultrafeeder:
    image: ghcr.io/sdr-enthusiasts/docker-adsb-ultrafeeder:latest
    restart: unless-stopped
    ports:
      - "192.168.1.50:8080:80/tcp"
      - "192.168.1.50:30004:30004/tcp"
    environment:
      TZ: "Etc/UTC"
      LAT: "51.5000"
      LONG: "-0.1200"
      ALT: "35m"
```

This example does not configure external feeds or multilateration (MLAT). See the [Ultrafeeder configuration guide](https://github.com/sdr-enthusiasts/docker-adsb-ultrafeeder#readme) for those services.

### Apply the configuration

From the Compose directory, run the following commands. Substitute your service name if it differs from `ultrafeeder`.

```sh
docker compose config --quiet
docker compose up -d ultrafeeder
docker compose ps ultrafeeder
```

Open `http://192.168.1.50:8080/` or your existing map URL. The map can be empty until messages arrive. Allow TCP `30004` from the receiver on your LAN. Do not forward this port from the internet.

## 2. Install the firmware

### Build on your computer

Install Git, Bash, Bun, Node.js 22.12 or later and Docker. Start Docker. From the root of this repository, run:

```sh
./tools/build.sh          # C5 boards: firmware/build/adsb_p4.bin
./tools/build.sh c6       # Experimental C6 boards: firmware/build-c6/adsb_p4_ev_c6.bin
./tools/build.sh eth      # Experimental Ethernet boards: firmware/build-eth/adsb_p4_eth.bin
```

The script checks the RTL-SDR driver, builds the web interface and embeds it in the ESP-IDF 5.5.4 application. It does not flash the board or update coprocessor firmware. Only the C5 build on the ESP32-P4-NANO-WIFI6-DB is supported. The C6 and Ethernet builds are experimental and have no hardware test evidence. See [docs/multi-board-architecture.md](docs/multi-board-architecture.md) for the board matrix and limits.

### First wired installation

**Do not write `adsb_p4.bin` alone to a factory board.** The factory partition layout differs from this firmware's two application slots. Always write the complete manifest from one profile build. Never mix files from different builds, and never install a different profile's image over the air. Verify the board revision and flash size before you continue. Wi-Fi builds also require ESP-Hosted slave firmware 2.12.9.

1. Connect the P4 to your computer with a USB data cable. Identify the P4 serial port.
2. Back up the entire flash and verify that you can restore it. Stop if you cannot verify the backup.
3. For a factory conversion, start with clean nonvolatile settings and an empty second application slot. The normal flash command does not erase unused regions. **A full erase removes the factory application and all settings.** Only erase after you verify the backup and target device.
4. Use the ESP-IDF 5.5.4 `esptool.py` on the computer connected to the board. Replace `PORT` with the P4 serial port. Run the command from the selected profile's build directory so the paths in `flash_args` resolve. Use only files from that one directory: `firmware/build` for C5, `firmware/build-c6` for C6, or `firmware/build-eth` for Ethernet.

```sh
cd firmware/<profile-build-dir> && esptool.py --chip esp32p4 --port PORT --baud 460800 write_flash @flash_args
```

Replace `<profile-build-dir>` with `build` for C5, `build-c6` for C6 (experimental), or `build-eth` for Ethernet (experimental). The `flash_args` file must come from that same build. The `&&` chain stops the flash if the directory change fails.

The generated `flash_args` specifies the bootloader, partition table, initial OTA data and application. Check the offsets against `flasher_args.json` from the same build. Do not reuse offsets from the factory firmware.

Connect the antenna to the Blog V3 and plug the dongle into the board's USB-A port. Restart the P4 if it does not start automatically. You can configure Wi-Fi without the dongle, but you need it to receive aircraft.

## 3. Connect the receiver to the network

### Ethernet builds

1. Connect an Ethernet cable between the board's RJ45 port and a network with a DHCP server.
2. Find the receiver's address in the router's DHCP leases, or open `http://adsb-p4-XXXX.local/` where `XXXX` is the last four digits of the Ethernet MAC address. The serial log prints the assigned address.
3. Open the web interface and select **Network → Device name** to change the device name or hostname. The name applies immediately. The hostname applies after you restart the receiver.

Without DHCP the receiver still starts and receives aircraft. It has no network address until a lease arrives.

### Wi-Fi builds

1. Join the receiver's `ADSB-P4-XXXX` hotspot with the default password `987654321`. Stay connected even if your phone reports no internet access.
2. Open <http://192.168.254.1/> if the setup page does not appear.
3. Enter a device name and a hostname, for example `adsb-p4`. Select **Next**.
4. Select your **Wi-Fi** network, enter its password and select **Connect**. The receiver joins 2.4 GHz or 5 GHz automatically. C6 boards have 2.4 GHz only, so a 5 GHz-only network cannot join there. After the station connects, the setup hotspot may move to the station channel or disappear.
5. Join the selected network on your phone or computer. Open `http://adsb-p4.local/` using the hostname you chose. If `.local` does not resolve, use the receiver's address from your router's DHCP leases.
6. Select **Confirm network** within **three minutes**. Otherwise the receiver restores the previous settings.

If the receiver cannot join the network, try the setup hotspot again after 30 seconds. Check the network name and password. On C6 builds, use a 2.4 GHz network.

## 4. Send messages to Ultrafeeder

Open the **receiver's** web interface, not the Ultrafeeder map. Select **Network → Beast output**.

| Setting | Example | What to enter |
| --- | --- | --- |
| Server IPv4 address | `192.168.1.50` | Docker host's LAN IPv4 address, without `http://`, a port or a path |
| TCP port | `30004` | Host port published for Beast input |
| Forward messages | On | Enable the outgoing stream |

Select **Save**. The receiver saves the destination and forwarding state for the next boot. Saving the settings does not prove that the connection succeeded.

## 5. Verify reception from antenna to map

1. On the P4, open **Receiver**. Check that the USB device is attached and the profile identifies the Blog V3. Leave gain and decoder settings at their defaults for the first check.
2. Open **Overview**. With nearby traffic, **Messages** should rise above zero. **Beast output** shows the destination address and port when connected.
3. Open **Diagnostics → Beast output**. Check **Records sent** twice while messages arrive. The count should increase.
4. Open the Ultrafeeder map. Look for fresh aircraft updates. Not every Mode S message contains a position. If you have other inputs, map activity alone does not verify this P4.

### Troubleshooting

| Symptom | What to check |
| --- | --- |
| No networks appear | Check coverage at the antenna site. Enter the name manually for a hidden network. On C6 builds, only 2.4 GHz networks can join. |
| **Waiting for samples** | Check the USB-A connection, dongle profile and receiver power before changing Docker settings. |
| Messages stay at zero | Check the antenna, cable and local traffic. A TCP connection cannot supply missing radio data. |
| **Connecting…** or **Waiting for a connection** | Verify the Docker host IP, published TCP port and firewall. Guest Wi-Fi isolation can block access to LAN devices. |
| Records increase but the map is empty | Check the map URL and Ultrafeeder logs. Verify the antenna coordinates and allow time for aircraft position reports. |

For a bridge-networked service, run `docker compose port ultrafeeder 30004` in the Compose directory to see the published address. A binding to `127.0.0.1` is not reachable from the P4. Use `docker compose logs --tail=100 ultrafeeder` to check startup and input errors.

## Update a working receiver

Use over-the-air (OTA) updates only after the wired installation with the two-slot layout. Build the new firmware first. Install `curl` and `jq` on the computer that will upload it. From the repository root, replace `HOST` with the **P4's** hostname or IP address, not the Ultrafeeder host.

```sh
./tools/ota.sh HOST
```

The script uploads `firmware/build/adsb_p4.bin` by default and confirms the trial image after the receiver reports the expected image in the new slot and signals readiness. For an experimental profile, pass its image explicitly, for example `./tools/ota.sh HOST firmware/build-c6/adsb_p4_ev_c6.bin`. Upload only an image built for the same profile as the running firmware. The receiver rejects other images before it touches flash. After the restart, check that **Records sent** increases again.

## ESP32-P4 hardware optimizations

The decoder runs pinned to Core 1 at 400 MHz (Core 0 handles USB host, Wi-Fi SDIO, HTTP and Beast TCP). At 2.4 Msps, each 16 KiB block holds 8,192 CU8 IQ pairs and arrives every **3,413 µs**.

The firmware pairs portable C optimizations with hand-written **ESP32-P4 PIE 128-bit SIMD** (`xespv`) and zero-overhead hardware-loop (`xesploop`) kernels. All PIE assembly files are registered only under `CONFIG_IDF_TARGET_ESP32P4` and fall back to portable C on other targets.

### Optimizations implemented

- **Candidate path (`firmware/main/decoder/modes.c`):** Replaced the per-bit CRC loop in `parity()` with a 256-entry byte table and added early-abort in `slice()` at bit 4 for downlink formats `valid()` cannot accept, cutting parity calls by ~90% (to ~1.1–1.7 calls/block) and adding `ADSB_PROFILE`-only per-block attempt counters.
- **Branchless C and per-file `-O3` (`firmware/main/decoder/modes.c`, `firmware/main/CMakeLists.txt`):** Enabled `-O3` on `modes.c` and `autogain.c`, replaced the two data-dependent `x > y` branches in magnitude conversion with branchless integer min/max, and switched `scan()` to a direct pointer walk.
- **PIE 128-bit SIMD magnitude conversion (`firmware/main/decoder/modes_mag_pie.S`):** Converts 16 CU8 pairs per hardware-loop iteration using `esp.vld.128.ip` / `esp.ld.128.usar.ip` + `esp.src.q`, `esp.vunzip.8`, unsigned `max/min/sub` for `|u - 128|`, `esp.vmul.u8` (`SAR = 3`), `esp.vadd.u8`, and mirrored 16-byte aligned `esp.vst.128.ip` stores (`out` and `out + 512`), bit-exact across all 65,536 CU8 pairs.
- **PIE 128-bit SIMD `pulse_floor()` scanner (`firmware/main/decoder/modes_scan_pie.S`):** Evaluates the exact algebraic equivalent of all four `pulse_floor()` gates (`3 * min(m[0]+m[1], 2*m[3], 2*m[9], m[11]+m[12]) > quiet + 12`) across 8 offsets at a time with rolling 16-byte aligned loads, `esp.vzip.8`, `esp.vcmp.gt.u16`, and `esp.max.u16.a`, falling back to scalar `pulse_floor()` only on 8-offset hit windows.
- **PIE rail-clipping counter and 32 KiB gain meter (`firmware/main/receiver/gain_clip_pie.S`, `firmware/main/receiver/autogain.c`):** Counts rail-clipped pairs (`0` or `255` on either channel) across all 8,192 pairs/block in 128-bit PIE SIMD, shrinks the readsb amplitude lookup table from 128 KiB to a 32 KiB symmetric quadrant (**96 KiB** internal HP SRAM freed), and strides 56-pair amplitude windows 1-in-4 (5,358 sampled windows per 0.5 s interval) while keeping rail-clipping counts exact.

### Measured performance progression

Measured live on the ESP32-P4 at 400 MHz with `ADSB_PROFILE=ON` (decoder mask 51, automatic gain 338–364, zero dropped blocks, gaps or overruns across all runs):

| Stage | `scheduled_us` / block | `meter_scheduled_us` | Core 1 load (`3,413 µs` budget) | Free internal SRAM (`heap_free`) | `queue_peak` |
| --- | --- | --- | --- | --- | --- |
| Baseline + candidate-path cuts | ~1,420 µs (1,380–1,458) | 182–191 µs | ~42% | 53.6 KiB | 10 |
| Branchless C + per-file `-O3` | 1,341.7 µs avg | 182.0 µs | ~39% | 53.6 KiB | 10 |
| PIE 128-bit magnitude conversion | 940.4 µs avg | 184.3 µs | 27.5% | 53.6 KiB | 4 |
| PIE 128-bit `pulse_floor()` scanner | 726.7 µs avg | 185.8 µs | 21.3% | 53.6 KiB | 2 |
| PIE rail-clipping + 32 KiB strided meter | **612.9 µs avg (-57%)** | **138.9 µs (-25%)** | **18.0% (~5.6× headroom)** | **150.7 KiB (+97 KiB)** | **2–3** |

## Source layout

- `firmware/main/` is one ESP-IDF component. `app_main.c` starts the receiver. Subdirectories group acquisition and gain control, decoding, output, history, networking, web services and system management.
- `firmware/patches/esp_rtl_sdr/` contains the ordered patches for `esp-rtl-sdr` v0.99. The build uses `legacy/` only to recognize an older checkout. Do not edit the generated driver in `firmware/components/`.
- `ui/` contains the Preact interface. Run `bun install --frozen-lockfile` and `bun run build` there to check and package the UI separately.
- `tools/` contains the build and update scripts.

## License

This project is licensed under the GNU Affero General Public License version 3, unless a file states different terms. See [LICENSE](LICENSE) for the full text. Five first-party files keep the terms in their SPDX headers, which state `GPL-3.0-or-later`: `firmware/main/output/feed_config.h`, `firmware/main/network/pd_net_dns.c`, `firmware/main/system/settings.h`, `ui/src/icons.ts` and `ui/src/components/Icon.tsx`.

Third-party components keep their own licenses. See the license files in their directories, such as `firmware/components/esp_rtl_sdr/LICENSE` and the managed components under `firmware/managed_components/`.
