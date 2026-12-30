<a id="readme-top"></a>

<div align="center">

# ESP32-P4 ADS-B Receiver for Ultrafeeder

**Dedicated 1090 MHz Mode S and ADS-B receiver for Ultrafeeder, with zero OS maintenance.**

Receive aircraft broadcasts through an RTL-SDR USB dongle, decode locally with ESP32-P4 vector instructions, and push Beast TCP directly to [Ultrafeeder](https://github.com/sdr-enthusiasts/docker-adsb-ultrafeeder) over Ethernet or Wi-Fi 6.

[![Build status](https://github.com/bradsjm/esp32-p4-adsb/actions/workflows/build.yml/badge.svg)](https://github.com/bradsjm/esp32-p4-adsb/actions/workflows/build.yml)
[![Latest release](https://img.shields.io/github/v/release/bradsjm/esp32-p4-adsb?color=1F63E6)](https://github.com/bradsjm/esp32-p4-adsb/releases)
[![License](https://img.shields.io/github/license/bradsjm/esp32-p4-adsb?color=1F63E6)](LICENSE)
![Hardware: ESP32-P4](https://img.shields.io/badge/hardware-ESP32--P4-1F63E6)

[Features](#what-you-get) &nbsp;•&nbsp;
[Hardware](#hardware-requirements) &nbsp;•&nbsp;
[Architecture](#architecture-and-web-interface) &nbsp;•&nbsp;
[Install](#1-prepare-ultrafeeder) &nbsp;•&nbsp;
[Network](#3-network-setup-ethernet-and-wi-fi) &nbsp;•&nbsp;
[OTA Updates](#5-upgrade-and-roll-back-firmware) &nbsp;•&nbsp;
[Prometheus](#monitor-with-prometheus) &nbsp;•&nbsp;
[Build](#build-from-source)

<br>

<img src="docs/images/hero.png" alt="ESP32-P4 ADS-B Receiver pipeline: RTL-SDR USB to ESP32-P4 SIMD decoder to Ethernet or Wi-Fi 6 to Ultrafeeder" width="100%">

</div>

The ESP32-P4 is a dual-core 400 MHz microcontroller with USB Host and 128-bit PIE vector math instructions. It runs one dedicated firmware image directly from internal flash, with no Linux operating system to configure, patch, or protect from SD card corruption.

> [!NOTE]
> **Hardware testing status:** Only the **C5 (dual)** variant (`Waveshare ESP32-P4-NANO-WIFI6-DB`) with the **RTL-SDR Blog V3/V3c** dongle has been verified by the author. The C6 dual, Ethernet-only, and other RTL-SDR profiles are built and validated in CI but untested on physical hardware.

## What You Get

- ⚡ **SIMD Real-Time Decoding:** Core 1 runs 128-bit PIE vector assembly to process 2.4 MS/s I/Q blocks in 720 us (21% of the 3,413 us arrival window) with zero dropped blocks.
- 📡 **Outbound Beast TCP Push:** Connects directly to Ultrafeeder on port `30004` with no USB dongle or polling connector on the server host.
- 🎛️ **Automatic Gain Control:** Implements `readsb`'s noise-based automatic gain algorithm with live manual adjustments and signal-strength monitoring.
- 🖥️ **Offline Embedded Dashboard:** Six-view Preact UI fits in under 128 KiB compressed with live signal path, die temperature alerts, and optional microSD CSV history.
- 📶 **Low-Latency Ethernet and Wi-Fi 6:** Auto-selects Ethernet at boot, disables Wi-Fi modem sleep (`WIFI_PS_NONE`), supports 5 GHz band locks, and measures gateway jitter and queue delay.
- 🛡️ **Self-Healing Dual-Slot OTA:** Built-in service supervisor, crash trace persistence, recovery mode, and automatic 180-second trial rollback on failed updates.
- 📊 **Prometheus Metrics:** Optional `/metrics` endpoint exposing health state, message rates, decoder drops, Beast queue loss, die temperature, and declared USB current.

## Why ESP32-P4 Instead of a Raspberry Pi

Place this receiver near your antenna and run Ultrafeeder on your existing server or Docker host. The receiver handles radio capture, decoding, gain control, and network delivery as one self-contained appliance.

| Area | ESP32-P4 Receiver | Typical Raspberry Pi Feeder |
| --- | --- | --- |
| Operating system | None. Runs one firmware image from internal flash. | Linux distribution that requires OS updates and SSH access. |
| SD card reliability | Optional microSD card stores CSV history only. Power loss cannot corrupt an OS filesystem. | Root filesystem lives on the SD card and wears over time. |
| Firmware updates | Two-slot over-the-air (OTA) updates with automatic 180-second trial rollback and recovery mode. | Package upgrades or container updates without built-in dual-slot rollback. |
| Fault recovery | Built-in supervisor monitors USB capture, decoder, Beast sender, network, and HTTP service independently. | Requires external systemd units or manual restarts on stalls. |
| Initial setup | Join a setup hotspot or plug in Ethernet, then configure in a browser. | Image an SD card, configure SSH or Wi-Fi files, and install decoder software. |
| Ultrafeeder link | Pushes Beast TCP directly to Ultrafeeder on port `30004`. | Requires local `readsb` or a network connector to forward data. |
| Wi-Fi diagnostics | Disables modem sleep, supports 5 GHz band locks, and measures gateway latency, jitter, and queue delay in the UI. | Requires command-line tools to diagnose power saving, roaming, and link latency. |

## Hardware Requirements

### Supported ESP32-P4 Boards

Choose one image pair for your hardware. The C5 and C6 builds use Ethernet if a link is present at startup; otherwise, they use Wi-Fi.

| Variant | Board | Network | Build Profile | Release File Prefix | Testing Status |
| --- | --- | --- | --- | --- | --- |
| C5 (dual) | [Waveshare ESP32-P4-NANO-WIFI6-DB](https://www.waveshare.com/esp32-p4-nano-wifi6-db.htm) | Ethernet or 2.4/5 GHz Wi-Fi 6 (ESP32-C5) | `c5` | `adsb-p4-nano-wifi6-db` | Tested by author |
| C6 (dual) | [Espressif ESP32-P4-Function-EV-Board v1.5.2](https://docs.espressif.com/projects/esp-dev-kits/en/latest/esp32p4/esp32-p4-function-ev-board/user_guide.html) or [Waveshare ESP32-P4-NANO](https://www.waveshare.com/esp32-p4-nano.htm) | Ethernet or 2.4 GHz Wi-Fi (ESP32-C6) | `c6` | `adsb-p4-function-ev-c6` | Untested by author |
| Ethernet only | [Waveshare ESP32-P4-ETH](https://www.waveshare.com/esp32-p4-eth.htm) (or matching IP101 RMII board) | Wired Ethernet only (no Wi-Fi) | `eth` | `adsb-p4-eth` | Untested by author |

All variants require 16 MB flash, P4 silicon revision 3.1 through 3.99, active-low BOOT on GPIO35, and RESET on EN. Wi-Fi variants require ESP-Hosted 2.12.9 on the C5 or C6 coprocessor. Ethernet variants require IP101 at address 1, external clock on GPIO50, PHY reset on GPIO51, and the RMII pins in `firmware/main/network/network_eth.c`.

### Required Parts

- **Controller board:** One supported ESP32-P4 board from the table above.
- **RTL-SDR dongle:** One supported USB dongle from the table below.
- **1090 MHz antenna:** Antenna, coax cable, and SMA adapter for your dongle.
- **Power and cables:** 5 V USB-C power supply for normal operation, plus a USB data cable for initial flashing.
- **Ultrafeeder host:** Separate computer or server on the same LAN running Docker and Ultrafeeder.
- **Optional Ethernet cable:** Standard RJ45 patch cable if you use wired networking.
- **Optional microSD card:** Stores message rate, gain, and Wi-Fi signal history as CSV files. The receiver operates normally without an SD card.

### Supported RTL-SDR Dongles

The pinned [esp-rtl-sdr](https://github.com/hardcoreerik/esp-rtl-sdr) driver recognizes the profiles in [PROFILES.md](https://github.com/hardcoreerik/esp-rtl-sdr/blob/master/docs/PROFILES.md) automatically from USB descriptors. A dongle that matches none of these profiles cannot receive aircraft.

| Dongle | Tuner | Driver Profile | Reception on This Receiver |
| --- | --- | --- | --- |
| RTL-SDR Blog V3, V3c | R820T2 or R860 | `blog_v3_r820t2` | Verified |
| RTL-SDR Blog V4 | R828D | `blog_v4_r828d` | Unverified |
| RTL-SDR Blog V4 Lite | R828S | `blog_v4l_r828s` | Unverified |
| Nooelec NESDR SMArt V5 | R820 family | `nooelec_smart_v5_r820t2` | Unverified |
| Nooelec XTR | Elonics E4000 | `e4000_experimental` | Unverified |

## Architecture and Web Interface

The receiver splits radio DSP and networking across both ESP32-P4 cores and pushes decoded Beast records to Ultrafeeder. **The P4 opens the TCP connection.** You do not need a USB dongle on the Ultrafeeder host or a polling connector.

```mermaid
%%{init: {'theme': 'base', 'themeVariables': {'primaryColor': '#eef4ff', 'primaryBorderColor': '#1F63E6', 'primaryTextColor': '#0f172a', 'lineColor': '#1F63E6', 'secondaryColor': '#f8fafc', 'tertiaryColor': '#f1f5f9'}}}%%
flowchart LR
  ANT["1090 MHz Antenna"] --> SDR["RTL-SDR USB Dongle<br/>2.4 MS/s I/Q"]
  SDR -->|"USB-A Host"| C0_USB["ESP32-P4 Core 0<br/>USB Capture"]
  C0_USB -->|"16 KiB blocks"| C1["ESP32-P4 Core 1<br/>PIE SIMD Decoder + Gain"]
  C1 -->|"Mode S / ADS-B"| C0_NET["ESP32-P4 Core 0<br/>Beast Sender + Web UI + SD History"]
  C0_NET -->|"Ethernet or Wi-Fi 6<br/>Beast TCP :30004"| UF["Ultrafeeder Host<br/>Map + External Feeds"]
```

### Embedded Web Interface and Gain Control

The embedded Preact interface fits in under 128 KiB compressed and works completely offline across six views: **Overview**, **Receiver**, **Decoder**, **Network**, **Diagnostics**, and **Firmware**.

![Overview page showing Signal path, Reception now, Live trend, and Message history](docs/images/ui-overview.png)

| Capability | Details |
| --- | --- |
| **Signal path** | Shows live state for **Radio**, **Decoder**, **Ethernet** or **Wi-Fi**, and **Beast output** in message order. |
| **P4 die temperature** | Dashboard warns at **Elevated** (70 °C), **Warning** (80 °C), and **Critical** (90 °C). These are monitoring thresholds, not chip operating limits. Current reading is under **Diagnostics → Device and memory**. |
| **Live reception and history** | Tracks Mode S message rate, DF17 position rate, and aircraft count (counted after two DF17 messages in one minute), with a two-minute **Live trend** and optional SD card **Message history**. |
| **Automatic and monitored gain** | **Automatic** mode uses [readsb's gain algorithm](https://github.com/wiedehopf/readsb/blob/e970d08b560a0d87dd515571865d07a401907f86/readsb.c#L853-L949), starting near 30 dB and checking noise every 19 buffers (519 ms). **Fixed with monitoring** reports signal strength and a suggested step; **Fixed** disables monitoring. |
| **Live gain changes** | Adjusts manual gain while streaming on Blog V3, Nooelec NESDR SMArt V5, and Blog V4 Lite. Other profiles, initial gain settings, and tuner AGC changes pause reception briefly and exclude settling samples. |
| **Decoder profile** | Selects **Conservative**, **Balanced** (default), or **Maximum recovery**. Shows the enabled features, per-feature counts, and CPU cost where measured. |
| **Diagnostics and crash records** | Reports USB disconnects, dropped blocks, link disconnects, memory usage, automatic restarts, and persisted crash traces. |

On **Decoder**, select a profile to preview its features. Select **Save** to apply it. When a different profile starts, the receiver resets the session counts. The 15-minute, 1-hour, and session views show counts for the active profile only.

- **Conservative** enables **Remember more aircraft**, **Retry missed messages**, **Air-to-air replies**, and **Weak signals**. It does not repair bits.
- **Balanced** (default) adds **Single-bit repair** and **Damaged message headers**.
- **Maximum recovery** adds **Weak-bit broadcast repair (DF17/18)** and **Two-bit repair**. Two-bit repair applies only to weak-bit pairs and can increase the number of incorrect messages.

The receiver counts repair candidates separately from normal and extra broadcasts.

![Receiver page showing Receiver gain scale, Automatic gain mode, Message strength, and Noise levels](docs/images/ui-receiver.png)

On 29-step tuners with automatic gain control (AGC), the top step enables tuner AGC. The API and history CSV record `590` for tuner AGC (not 59 dB), report an unknown gain as `null`, and report a confirmed 0 dB as `0`.

## Performance

At 2.4 million sample pairs per second, the USB capture task delivers one 16 KiB block every 3,413 us.

- **Core 1 (DSP):** Runs ESP32-P4 PIE 128-bit vector instructions (`modes_mag_pie.S` and `modes_scan_pie.S`) to compute magnitudes, scan preambles, count clipped pairs, and sum gain windows.
- **Core 0 (System):** Handles USB transfers, Ethernet or ESP-Hosted Wi-Fi, the Beast client, SD history, and the HTTP server.

Measured in a live 400 MHz run with decoder mask `51` and `readsb` automatic gain (over 108,000 blocks):

| Metric | Measured Result |
| --- | --- |
| Block arrival interval | 3,413 us (16 KiB at 2.4 MS/s) |
| Mean processing time per block | 720 us (21% of the interval), including 244 us for gain measurement |
| Dropped blocks, gaps, USB errors, overruns | 0 |
| Peak decoder queue depth | 2 blocks |

Live elapsed times include CPU wait time on Core 1.

## 1. Prepare Ultrafeeder

Give your Docker host a stable LAN IPv4 address, such as a DHCP reservation. The examples below use `192.168.1.50`; replace it with your Docker host address. Port `30004` is the Beast input port (port `30005` is an output port).

If Ultrafeeder already accepts Beast TCP connections on your LAN, skip to [2. New Firmware Installation](#2-new-firmware-installation) or [3. Network Setup: Ethernet and Wi-Fi](#3-network-setup-ethernet-and-wi-fi).

### Option A: Existing Ultrafeeder Installation

For Docker bridge networking, add this port mapping under the Ultrafeeder service `ports:` list while keeping your existing map port, volumes, and feed settings:

```yaml
ports:
  - "192.168.1.50:30004:30004/tcp"
```

- If port `30004` is already published on the LAN, do not add it again.
- If you use `network_mode: host`, omit the `ports:` mapping because Ultrafeeder listens on the host directly.
- If you changed `READSB_NET_BEAST_INPUT_PORT`, match the container port on the right and enter the host port on the P4 (for example, `192.168.1.50:31004:30004/tcp` means the P4 sends to port `31004`).
- If the P4 replaces a USB dongle on the Docker host, unplug the old dongle and remove its `READSB_DEVICE_TYPE` setting and USB mapping.

### Option B: New Ultrafeeder Installation

Save this file as `compose.yaml` in a new directory on your Docker host. Set your time zone, host IPv4 address, and antenna coordinates (use the antenna location, not the server location).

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

This example starts a local map without external feeds or multilateration (MLAT). See the [Ultrafeeder configuration guide](https://github.com/sdr-enthusiasts/docker-adsb-ultrafeeder#readme) to add external feeds.

### Apply the Ultrafeeder Configuration

1. From the Compose directory, validate and start the container:

```sh
docker compose config --quiet
docker compose up -d ultrafeeder
docker compose ps ultrafeeder
```

2. Open `http://192.168.1.50:8080/` in a browser. The map stays empty until the P4 sends messages.
3. Allow TCP port `30004` from the P4 on your LAN firewall. Do not forward port `30004` from the internet.

## 2. New Firmware Installation

If the board already runs this firmware, use [5. Upgrade and Roll Back Firmware](#5-upgrade-and-roll-back-firmware) instead of erasing flash.

### Step 1: Download and Verify the Release Image

1. Open [GitHub Releases](https://github.com/bradsjm/esp32-p4-adsb/releases) and find your board prefix in [Supported ESP32-P4 Boards](#supported-esp32-p4-boards).
2. Download `SHA256SUMS.txt` and the matching `<prefix>-install.bin` file (for example `adsb-p4-nano-wifi6-db-install.bin`) from the same release.
3. Verify the file checksum in your download directory (on macOS, replace `sha256sum -c -` with `shasum -a 256 -c -`):

```sh
grep '  adsb-p4-nano-wifi6-db-install\.bin$' SHA256SUMS.txt | sha256sum -c -
```

4. Stop unless the output shows `OK`.

### Step 2: Check the Board and Back Up Factory Flash

Match the downloaded image to your board hardware. Wi-Fi variants also require ESP-Hosted 2.12.9 on the C5 or C6 coprocessor. Verify the board markings and coprocessor firmware separately because the P4 chip ID does not identify the board.

1. Disconnect the RTL-SDR dongle from the board.
2. Connect the P4 to your computer with a USB data cable and identify its serial port (`PORT`).
3. Install [standalone esptool v5](https://github.com/espressif/esptool/releases).
4. Run each inspection command separately and stop on any error:

```sh
esptool --chip esp32p4 --port PORT flash-id
esptool --chip esp32p4 --port PORT get-security-info
```

5. Confirm that the output reports P4 revision 3.1 through 3.99 and 16 MB flash. Stop if secure boot, flash encryption, or download restrictions are active or uncertain.
6. Create a new private directory for the factory backup, copy `adsb-p4-nano-wifi6-db-install.bin` into it, and back up the full 16 MiB flash:

```sh
esptool --chip esp32p4 --port PORT read-flash 0 ALL factory.bin
esptool --chip esp32p4 --port PORT verify-flash 0 factory.bin
```

### Step 3: Erase Flash and Write the Installation Image

> [!CAUTION]
> Stop unless you have a verified 16 MiB `factory.bin` backup and a tested way to restore it. The commands below erase the factory firmware and all stored settings.

1. Recheck the connected board and serial port.
2. Erase the flash, write your verified `-install.bin` image at offset `0`, and verify it (replace the filename for other variants):

```sh
esptool --chip esp32p4 --port PORT erase-flash
esptool --chip esp32p4 --port PORT write-flash 0 adsb-p4-nano-wifi6-db-install.bin
esptool --chip esp32p4 --port PORT verify-flash 0 adsb-p4-nano-wifi6-db-install.bin
```

3. Restart the board, connect the 1090 MHz antenna to the dongle, and plug the dongle into the P4 USB-A port.

<details>
<summary><b>Factory recovery: restore original flash backup</b></summary>

To restore the same board from its verified `factory.bin` backup, run:

```sh
esptool --chip esp32p4 --port PORT write-flash 0 factory.bin
esptool --chip esp32p4 --port PORT verify-flash 0 factory.bin
```

</details>

## 3. Network Setup: Ethernet and Wi-Fi

On dual-interface boards, the receiver selects its network once at startup. **Restart the board to switch between Ethernet and Wi-Fi.** Plugging or unplugging an Ethernet cable after startup does not switch interfaces.

```mermaid
%%{init: {'theme': 'base', 'themeVariables': {'primaryColor': '#eef4ff', 'primaryBorderColor': '#1F63E6', 'primaryTextColor': '#0f172a', 'lineColor': '#1F63E6', 'secondaryColor': '#f8fafc', 'tertiaryColor': '#f1f5f9'}}}%%
flowchart TD
  BOOT["Power on or reset"] --> GESTURE{"BOOT pressed for 1 s<br/>during first 2 s?"}
  GESTURE -->|"Yes"| TEMP["Temporary setup:<br/>ADSB-P4-XXXX hotspot<br/>(or DHCP on eth-only)"]
  GESTURE -->|"No"| ETHCHK{"Live Ethernet link<br/>within 5 s?"}
  ETHCHK -->|"Yes"| ETH["Start Ethernet<br/>(DHCP or saved fixed IP)"]
  ETHCHK -->|"No"| WIFICFG{"Wi-Fi credentials<br/>saved?"}
  WIFICFG -->|"Yes"| STA["Connect Wi-Fi station<br/>(hotspot opens after 60 s offline)"]
  WIFICFG -->|"No"| AP["Start ADSB-P4-XXXX<br/>setup hotspot"]
```

### Ethernet Setup and Fixed IP

#### First Connection with DHCP

1. Connect an Ethernet cable between the board's RJ45 port and a powered switch on a network with DHCP.
2. Power on or restart the board. The receiver detects the live link within five seconds and starts the dashboard directly without Wi-Fi setup.
3. Open `http://adsb-p4-XXXX.local/` (where `XXXX` is the last four hex digits of the Ethernet MAC address), or check your router's DHCP leases. The serial log also prints the assigned IPv4 address.
4. Open **Network** and expand **Device name** to change the display name or hostname. The display name applies immediately; the hostname applies after a restart.

#### Configure a Fixed Ethernet IP Address

1. Open **Network**, find **Ethernet address**, and expand **Change address**.
2. Select **Fixed address**.
3. Enter an unused IPv4 address outside your router's DHCP pool, the subnet mask, and the gateway. For example, if your DHCP pool is `192.168.1.100` to `192.168.1.200`, enter:
   - **IP address:** `192.168.1.60`
   - **Subnet mask:** `255.255.255.0`
   - **Gateway:** `192.168.1.1` (leave blank on an isolated network)
4. Select **Save**.
5. Restart the receiver from **Diagnostics** (**Restart receiver**) or press RESET on the board.

The receiver uses the gateway for DNS and time synchronization. If the gateway does not provide DNS or time access, history records use boot number and uptime instead of UTC timestamps.

To return to DHCP later, select **DHCP**, select **Save**, and restart. On a dual board, you can also unplug Ethernet and restart into Wi-Fi to fix a wrong static address.

#### Pre-Configure Wi-Fi While on Ethernet

On a dual board connected over Ethernet, open **Network** and use **Wi-Fi settings**. Save a network name, password (or **Open network**), and Wi-Fi band separately. Saving does not scan or interrupt Ethernet. Unplug the Ethernet cable and restart to switch to Wi-Fi.

### Wi-Fi Setup

1. Make sure no live Ethernet cable is connected, then power on the board.
2. Join the `ADSB-P4-XXXX` Wi-Fi hotspot from a phone or computer with password `987654321`. Stay connected even if your device reports no internet access.
3. Open `http://192.168.254.1/` if the setup page does not open automatically.
4. Enter a device name and hostname (for example `adsb-p4`), then select **Next**.
5. Select your Wi-Fi network, enter its password, and select **Connect**. Dual-band C5 boards join 2.4 GHz or 5 GHz automatically; C6 boards support 2.4 GHz only.
6. Reconnect your device to your normal Wi-Fi network. Open `http://adsb-p4.local/` or use the IPv4 address from your router's DHCP leases.
7. Select **Confirm network** within **three minutes**. If you do not confirm, the receiver restores its previous settings.

If the receiver cannot join the saved network, wait 30 seconds and rejoin the setup hotspot to check the network name and password. Wi-Fi always uses DHCP.

### Wi-Fi Latency: Identify and Reduce Delays

Wireless congestion, modem sleep, and weak access point links cause queued Beast records to stall or expire. The receiver includes built-in controls to lower Wi-Fi latency and live metrics to locate where delays occur.

![Network page showing Output now delay gauge, Wi-Fi link latency and signal metrics, and Wi-Fi band settings](docs/images/ui-network-wifi.png)

- **Modem sleep disabled automatically (`WIFI_PS_NONE`):** At every Wi-Fi station start, the receiver disables power saving to prevent packet buffering delays. Check **Network** > **Wi-Fi link** > **Connection details** (**Wi-Fi power saving: Off**) or `/api/info` (`wifi_power_save`).
- **5 GHz band selection:** Open **Network** > **Wi-Fi settings** > **Wi-Fi band** on dual-band C5 boards. The 5 GHz band usually has less interference and lower latency than 2.4 GHz:
  - **Automatic** (default): Prefers 5 GHz whenever its signal is within 10 dB of the strongest 2.4 GHz signal.
  - **Prefer 5 GHz:** Tries 5 GHz for 15 seconds first, then falls back to 2.4 GHz if needed.
  - **5 GHz only:** Locks the receiver to 5 GHz. If 5 GHz disappears, it alternates between one minute of retries and three minutes of 2.4 GHz hotspot access.
  - **Prefer 2.4 GHz** / **2.4 GHz only:** Use only when 5 GHz cannot reach the antenna site.
  - Changing the band interrupts Beast output and requires **Confirm network** within three minutes on the new connection.
- **Controlled background roaming:** The receiver does not roam on brief signal dips. It scans in the background if signal stays below `-75 dBm` for 15 s or `-82 dBm` for 5 s, and switches only if another access point is `-70 dBm` or better and 10 dB stronger. After a scan, it waits two minutes on no switch and five minutes after a switch.

<details>
<summary><b>Wi-Fi latency measurements and automated UI warnings</b></summary>

#### Measurements That Identify Wi-Fi and Output Latency

Open **Network** and compare **Wi-Fi link** (right column) against **Output now** (left column):

| Measurement | Where to Find It | What It Tells You |
| --- | --- | --- |
| **Gateway latency** and **Ping loss** | **Wi-Fi link** | 5-minute mean round-trip time and loss from 5-second pings to your router. High values point to wireless interference or a weak link. Some routers block pings, so zero replies alone does not prove a fault. |
| **Latency variation** (jitter) | **Wi-Fi link** > **Connection details** | Mean absolute change between successive gateway replies. High variation indicates airtime contention even when average latency looks low. |
| **Signal** and **Wi-Fi signal history** | **Wi-Fi link** and chart below | Current dBm, 5-minute min/max range, and SD card history plotted against the `-75 dBm` weak-signal line. |
| **Longest delay** and **Expired** | **Output now** | Maximum time from Beast enqueue to local TCP socket acceptance over the last 5 minutes. Queued records expire after `1,000 ms`. |
| **Records lost** and **Connections and queue** | **Output now** disclosures | Separates losses by cause (**Not connected**, **Expired**, **Queue full**, **Send failed**, **Connection closed**). Shows peak queue depth and last disconnect cause. |

#### Automated Latency and Link Warnings

The UI flags conditions automatically on **Overview** (**Signal path**) and **Network**:

| Warning | Trigger Condition | Likely Cause and Next Check |
| --- | --- | --- |
| **Slow gateway** | Mean gateway latency `>= 50 ms` or ping loss `>= 5%` after 12 probes | Wireless congestion or router delay. If **Output now** shows delay `>= 250 ms`, check channel load or switch to **Prefer 5 GHz**. |
| **Delayed** (Beast output) | Socket acceptance delay `>= 250 ms` in last 5 minutes | If **Gateway latency** is low, check the Ultrafeeder host CPU, disk, or firewall. |
| **Records expired** | Any Beast record exceeded `1,000 ms` in the queue in the last 5 minutes | Sustained network stall or unresponsive Ultrafeeder host. Check **Connections and queue** and Ultrafeeder logs. |
| **Weak signal** | Signal stayed below `-75 dBm` for 15 s or `-82 dBm` for 5 s | Move the antenna or board, adjust access point placement, or switch to Ethernet. |
| **Power saving not set** / **unknown** | Coprocessor did not confirm `WIFI_PS_NONE` | Modem sleep may add latency spikes. Inspect **Connection details** for IDF error codes and verify ESP-Hosted 2.12.9. |

</details>

<details>
<summary><b>Temporary network setup (BOOT button recovery gesture)</b></summary>

Use this procedure if you cannot reach the receiver on its saved network or need to reset a wrong static Ethernet address without erasing flash.

1. Leave the **BOOT** button released, then tap and release **RESET**.
2. During the first two seconds of application startup, hold **BOOT** for one second and release it. Do not press **BOOT** during reset, flashing, updates, or normal Ethernet use.
3. On Wi-Fi-capable boards, join `ADSB-P4-XXXX` (password `987654321`) and open `http://192.168.254.1/`. Only the hotspot runs, even with Ethernet connected. Save Wi-Fi or Ethernet changes separately.
4. On Ethernet-only boards, the same gesture temporarily selects DHCP so you can find the board in your router's leases.
5. Restart without pressing **BOOT** to exit temporary setup. If you save nothing, the previous settings remain active.

</details>

## 4. Send Messages to Ultrafeeder and Verify

### Configure Beast Output on the P4

1. Open the receiver's web interface and select **Network**.
2. In the **Beast output** card, enter your Ultrafeeder host details:

| Field | Example | Value to Enter |
| --- | --- | --- |
| **Server IPv4 address** | `192.168.1.50` | Docker host LAN IPv4 address (no `http://`, port, or path) |
| **TCP port** | `30004` | Host port published for Beast input |
| **Forward messages** | On | Enable outbound Beast streaming |

3. Select **Save**. The receiver stores the destination across reboots.

### Verify Reception From Antenna to Map

1. Open **Receiver** on the P4. Confirm that **Radio details** shows **USB device: Attached** and a matching dongle profile. Leave gain on **Automatic** for the first check.
2. Open **Overview**. Check **Signal path** for green checks across **Radio**, **Decoder**, **Ethernet** or **Wi-Fi**, and **Beast output**.
3. Wait at least 10 seconds with nearby air traffic. Confirm that **Messages** rises above zero and **Beast output** shows **Sent in last 10 s**.
4. Open the Ultrafeeder map (`http://192.168.1.50:8080/`) and confirm that aircraft appear. Not every Mode S message contains position coordinates.

> [!NOTE]
> **Connected** means the TCP socket is open with no recent send observed. Neither **Connected** nor **Sent in last 10 s** proves that Ultrafeeder accepted the packets into its map. If readings pause or disconnect, the page header displays the age of the last reading and turns live values gray.

<details>
<summary><b>Troubleshooting reception and Ultrafeeder delivery</b></summary>

| Symptom | What to Check |
| --- | --- |
| No Wi-Fi networks appear | Check signal coverage at the antenna site. Enter hidden SSIDs manually. C6 builds see 2.4 GHz networks only. |
| **Waiting for RTL-SDR** or **Waiting for samples** | Check the USB-A cable, 5 V USB-C power, and [Supported RTL-SDR Dongles](#supported-rtl-sdr-dongles). Do this before changing Docker settings. |
| Messages stay at zero | Check the 1090 MHz antenna, coax connector, and local air traffic. |
| Beast output stays on **Connecting** | Check the Docker host IPv4 address, published TCP port `30004`, host firewall, and guest Wi-Fi client isolation. |
| Records sent increase but map stays empty | Check Ultrafeeder logs (`docker compose logs --tail=100 ultrafeeder`) and coordinates. Run `docker compose port ultrafeeder 30004` to confirm LAN binding. |

</details>

## 5. Upgrade and Roll Back Firmware

Use over-the-air (OTA) updates only after completing the two-slot wired installation. If an Ethernet address change is pending, restart first. Keep the Ethernet cable state unchanged during upload, restart, verification, and confirmation.

> [!IMPORTANT]
> **Older Wi-Fi-only profiles:** If you installed the separate `c5-wifi` or `c6-wifi` image, the receiver rejects the dual profile over OTA. For a compatible update, run `./tools/build.sh c5-wifi` or `./tools/build.sh c6-wifi` and upload the matching application from `firmware/build-c5-wifi/` or `firmware/build-c6-wifi/`. To switch profiles, follow the [wired installation procedure](#2-new-firmware-installation) (this erases saved settings).

![Firmware page showing Running firmware, Previous firmware restore button, and Application image upload](docs/images/ui-firmware.png)

### Upgrade in the Web Interface

1. Download `SHA256SUMS.txt` and the matching `<prefix>-ota.bin` file from [GitHub Releases](https://github.com/bradsjm/esp32-p4-adsb/releases). Never upload `-install.bin` or a different variant.
2. Verify the checksum in your download directory (replace the filename for other variants):

```sh
grep '  adsb-p4-nano-wifi6-db-ota\.bin$' SHA256SUMS.txt | sha256sum -c -
```

3. Open **Firmware** on the receiver and choose the verified `-ota.bin` file under **Application image (.bin)**.
4. Select **Install firmware** and keep the browser tab open through **Upload**, **Restart**, **Verify**, and **Confirm**.
5. Check the new version and build date under **Running firmware**, then verify **Sent in last 10 s** on **Overview**.

If the new image fails to boot cleanly or is not confirmed within 180 seconds, the receiver rolls back to the previous slot automatically.

### Roll Back Manually

1. Open **Firmware**.
2. Under **Previous firmware**, select **Restore previous firmware** and confirm the prompt.
3. Wait for the restart and verification steps to complete. To return to the newer firmware later, upload it again.

### Upgrade From the Command Line

Install `curl` and `jq`, then run `tools/ota.sh` from the repository root. Replace `HOST` with the receiver's hostname or IPv4 address (not the Ultrafeeder host).

```sh
./tools/ota.sh HOST path/to/adsb-p4-nano-wifi6-db-ota.bin
```

Without a second argument, the script uploads `firmware/build/adsb_p4.bin`. For other variants, pass the matching `-ota.bin` or build image (for example `./tools/ota.sh HOST firmware/build-c6/adsb_p4_ev_c6.bin`). The receiver rejects images built for a different profile before writing flash.

<details>
<summary><b>Diagnose a startup or trial rollback (/api/startup and /api/info)</b></summary>

Open `/api/startup` on builds with startup diagnostics to inspect the current boot, previous recorded boot, and most recent trial. Compare `elf_sha256` and `boot_id` to separate builds and restarts.

- `first_ms`: Milliseconds since boot when each milestone first occurred.
- Wi-Fi milestones: Compare station starts, stops, connect calls, `associated`, `last_bssid`, `last_channel`, `got_ip`, and `lease_check` (`verified` confirms IP, SSID, and lease generation). Ethernet boots report `lease_check: "not_checked"`.
- `http_ticks`, `info_request`, `trial_ready`: Successful local TCP socket probes on the HTTP task, status requests, and trial confirmation readiness.
- `health_reason`: `0` OK, `1` acquisition, `2` decoder, `3` sender, `4` network, `5` HTTP, `6` USB disabled, `7` unsupported radio, `8` manual restart.
- Checkpoints write to NVS (not the SD card) near 10 s, 45 s, and 165 s in trial mode. A nonzero `storage_error` means incomplete diagnostics.

Check `/api/info` under `sockets`. The server accepts four HTTP clients at a time (`http_limit`). The count (`http_clients`) includes your request. The system limit (`limit`) also covers three server sockets, Beast output, Wi-Fi gateway checks, and a spare socket.

`probe_failures` counts failed socket probes since boot. `last_errno` retains the last error (`23` means no socket slot was available). During normal operation, the supervisor restarts the receiver after 30 seconds without a successful probe. A successful probe does not verify external network access.

</details>

## Monitor with Prometheus

The Prometheus endpoint is disabled by default. Anyone on your LAN can read `/metrics` without a password when enabled; do not expose the receiver to the internet.

**Diagnostics > Device and memory** shows the P4 die temperature (not ambient air temperature). **Receiver > Radio details** shows the maximum USB current the dongle declares (`bMaxPower`), not its actual draw.

| Reading | `/api/info` | `/metrics` Gauge |
| --- | --- | --- |
| P4 die temperature | `die_temperature_c` (°C) | `adsb_die_temperature_celsius` |
| Declared USB maximum | `receiver.usb_max_power_ma` (mA) | `adsb_radio_usb_max_power_amperes` (A) |

If the sensor cannot read the temperature or the dongle is absent, the API returns `null` for that reading and Prometheus omits the gauge.

### Enable and Configure Scraping

1. Open **Network** on the receiver, turn on **Prometheus endpoint** in the **Monitoring** card, and select **Save**.
2. Copy the displayed endpoint URL (for example `http://192.168.1.60/metrics`). Reserve the receiver's IPv4 address in DHCP.
3. Add this job under `scrape_configs:` in `prometheus.yml`, replacing `192.168.1.60` with your receiver's address:

```yaml
scrape_configs:
  - job_name: adsb_receiver
    scrape_interval: 15s
    scrape_timeout: 5s
    metrics_path: /metrics
    static_configs:
      - targets: ['192.168.1.60:80']
```

4. Validate the configuration and metrics output from the Prometheus host, then reload Prometheus:

```bash
set -o pipefail
promtool check config prometheus.yml
curl -fsS http://192.168.1.60/metrics | promtool check metrics
```

5. Check **Status** > **Targets** in Prometheus and confirm that `adsb_receiver` is **UP** (`up{job="adsb_receiver"} == 1`). For HTTP 404, verify that monitoring is enabled and the receiver is outside recovery mode.

### Useful Health Queries

| PromQL Query | What It Checks |
| --- | --- |
| `adsb_health_state == 1` | Active state: `starting`, `waiting`, `running`, `degraded`, or `recovering`. |
| `adsb_radio_present` and `adsb_decoder_active` | Both equal `1` during active reception, even with zero aircraft in range. |
| `rate(adsb_messages_total[5m])` | Validated Mode S messages per second over 5 minutes. |
| `increase(adsb_decoder_dropped_blocks_total[5m])` | Sample blocks dropped because the decoder queue filled. |
| `adsb_beast_enabled == 1 and adsb_beast_connected == 0` | Beast output is enabled but currently disconnected. |
| `increase(adsb_beast_records_lost_total[5m])` | Beast records lost before local socket acceptance. |

Counters reset to zero on reboot and can wrap at 32 bits. Apply `rate` or `increase` per receiver before aggregating. Unavailable readings (such as gain during tuner AGC or Wi-Fi metrics on Ethernet) are omitted.

## Build From Source

### Build Prerequisites and Profiles

Install Git, Bash, Bun, Node.js 22.12 or later, and Docker. Start Docker and run `./tools/build.sh` from the repository root.

| Command | Hardware and Network | Application Image |
| --- | --- | --- |
| `./tools/build.sh c5` (default) | Waveshare ESP32-P4-NANO-WIFI6-DB, Ethernet or dual-band Wi-Fi | `firmware/build/adsb_p4.bin` |
| `./tools/build.sh c6` | Espressif ESP32-P4-Function-EV-Board v1.5.2, Ethernet or 2.4 GHz Wi-Fi | `firmware/build-c6/adsb_p4_ev_c6.bin` |
| `./tools/build.sh eth` | P4 with matching IP101 RMII wiring, Ethernet only | `firmware/build-eth/adsb_p4_eth.bin` |
| `./tools/build.sh all` | All three release profiles sequentially | All three directories above |

Add `--release` to any command above (for example `./tools/build.sh all --release`) to also generate `merged-binary.bin` from clean default settings. The build verifies the patched RTL-SDR driver, compiles the Preact UI into `ui/dist/index.html.gz`, and embeds it in the ESP-IDF 5.5.4 application. It does not flash the board or update coprocessor firmware.

Ethernet builds require the RMII pin mapping in `firmware/main/network/network_eth.c`, IP101 at address 1, external clock on GPIO50, and PHY reset on GPIO51. All profiles expect active-low BOOT on GPIO35 (shared with Ethernet TX) and RESET on EN.

### First Wired Install From a Source Build

> [!WARNING]
> **Do not flash `adsb_p4.bin` alone to a factory board.** Factory boards use a different partition layout than this firmware's two-slot layout.

1. Back up and verify the full 16 MiB flash, then erase flash as shown in [2. New Firmware Installation](#2-new-firmware-installation).
2. Flash the complete profile manifest from its build directory with ESP-IDF 5.5.4 `esptool.py`, replacing `<profile-build-dir>` (for example `build` or `build-c6`) and `PORT`:

```sh
cd firmware/<profile-build-dir> && esptool.py --chip esp32p4 --port PORT --baud 460800 write_flash @flash_args
```

Never mix files across builds or flash a different profile over the air. Check offsets against `flasher_args.json` from the same build.

<details>
<summary><b>Source layout and maintainer release checks</b></summary>

#### Source Layout

- `firmware/main/`: Single ESP-IDF component starting at `app_main.c`, organized into `receiver`, `decoder`, `output`, `history`, `network`, `web`, and `system`.
- `firmware/patches/esp_rtl_sdr/receiver.patch`: Project patch applied to `esp-rtl-sdr` v0.99. Edit the patch, not `firmware/components/esp_rtl_sdr/`.
- `ui/`: Preact web interface. Run `(cd ui && bun install --frozen-lockfile && bun run build)` to type-check and build `ui/dist/index.html.gz`.
- `tools/`: Build (`build.sh`), CLI update (`ota.sh`), and release packaging (`release.py`) scripts.

#### Maintainer Release Checks

Pull requests and pushes to `main` build and validate the `c5`, `c6`, and `eth` profiles. All three checks must pass before merge.

Use Conventional Commits for PR titles. Release Please reads the squash commits on `main`:

- `fix:` and `fix(deps):` trigger a patch release.
- `feat:` triggers a minor release.
- `feat!:` or a `BREAKING CHANGE:` footer triggers a major release.
- `docs:` and `chore:` do not trigger a release on their own.

Release Please opens or updates a PR for `PROJECT_VER` in `firmware/CMakeLists.txt`, `CHANGELOG.md`, and `.release-please-manifest.json`. After the checks pass, GitHub automatically squash-merges the PR. Release Please creates a draft release and tag `vX.Y.Z`. Do not push release tags manually.

The release workflow builds one `-install.bin` and one `-ota.bin` per profile. It publishes the release only after it verifies all six images, `adsb-p4-source.tar.gz`, and `SHA256SUMS.txt`. These checks do not test hardware.

Hosted Renovate manages the UI dependencies and GitHub Actions. On Mondays (UTC), it groups minor and patch updates that are at least seven days old. Routine major updates require approval in the Dependency Dashboard. For dependencies covered by Dependabot alerts, Renovate opens separate security PRs without the schedule, wait, or dashboard approval. Do not rely on alerts for GitHub Actions pinned to commit hashes or indirect Bun dependencies. GitHub automatically squash-merges minor and patch updates after checks pass. Merge all major updates manually, including major security fixes. Update ESP-IDF, its managed components, and the patched RTL-SDR driver manually.

To check packaging locally, replace `X.Y.Z` with `PROJECT_VER`. Append profile names to build a subset.

```sh
python3 tools/release.py vX.Y.Z
(cd firmware/build/release && sha256sum -c SHA256SUMS.txt)
```

</details>

<details>
<summary><b>Third-party libraries and acknowledgments</b></summary>

This project builds on the following open-source libraries, drivers, and tools:

| Component | Purpose | License |
| --- | --- | --- |
| [ESP-IDF](https://github.com/espressif/esp-idf) (v5.5.4) | Real-time OS, USB Host, Ethernet EMAC, HTTP server, NVS, and dual-slot OTA framework | Apache-2.0 |
| [esp-rtl-sdr](https://github.com/hardcoreerik/esp-rtl-sdr) (v0.99 + `receiver.patch`) | USB RTL-SDR driver and tuner profiles for ESP32 | GPL-2.0 |
| [ESP-Hosted](https://components.espressif.com/components/espressif/esp_hosted) (`esp_hosted` 2.12.9, `esp_wifi_remote` 1.6.5, `wifi_remote_over_eppp`, `eppp_link`, `esp_serial_slave_link`) | Dual-band Wi-Fi 6 networking over the ESP32-C5/C6 coprocessor | Apache-2.0 |
| [espressif/mdns](https://components.espressif.com/components/espressif/mdns) (1.14.1) | Local `.local` hostname discovery | Apache-2.0 |
| [readsb](https://github.com/wiedehopf/readsb) | Reference automatic gain control algorithm | GPL-3.0 |
| [Preact](https://preactjs.com/) (11.3.0) and [@preact/signals](https://github.com/preactjs/signals) (2.12.0) | Embedded offline web interface | MIT |
| [Lucide Icons](https://lucide.dev/) (v0.525.0) | Inline SVG interface icons in `ui/src/icons.ts` | ISC |
| [Ultrafeeder](https://github.com/sdr-enthusiasts/docker-adsb-ultrafeeder) | Target ADS-B aggregator, map, and feed container | GPL-3.0 |
| [esptool](https://github.com/espressif/esptool) | Serial flash inspection, backup, erase, and installation tool | GPL-2.0 |

</details>

## License

This project is licensed under the GNU Affero General Public License version 3. See [LICENSE](LICENSE) for the full text.

Third-party components keep their own licenses. See the license files in their directories, including `firmware/components/esp_rtl_sdr/LICENSE`, `firmware/managed_components/`, and the ISC notice in `ui/src/icons.ts`.

<div align="center">

<a href="#readme-top">↑ Back to top</a>

</div>
