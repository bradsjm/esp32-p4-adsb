# ADS-B receiver for Ultrafeeder

Use a Waveshare ESP32-P4-NANO-WIFI6-DB and a supported RTL-SDR dongle to receive aircraft broadcasts at 1090 MHz. The P4 decodes the radio signal and sends Mode S and ADS-B messages over Ethernet or Wi-Fi. [Ultrafeeder](https://github.com/sdr-enthusiasts/docker-adsb-ultrafeeder) runs on a separate host and displays aircraft on its map.

```text
1090 MHz antenna → supported RTL-SDR dongle → P4 USB-A → Ethernet or Wi-Fi → Ultrafeeder
                                             Beast over TCP → port 30004
```

### Supported RTL-SDR dongles

The pinned [esp-rtl-sdr](https://github.com/hardcoreerik/esp-rtl-sdr) driver recognizes the device profiles in its [PROFILES.md](https://github.com/hardcoreerik/esp-rtl-sdr/blob/master/docs/PROFILES.md). This receiver recognizes each profile and configures the attached dongle for 1090 MHz. Upstream implements each profile. Reception on this receiver is verified with the Blog V3. Reception with the other dongles on this receiver remains unverified:

| Dongle | Tuner | Driver profile |
| --- | --- | --- |
| RTL-SDR Blog V3, V3c | R820T2 or R860 | `blog_v3_r820t2` |
| RTL-SDR Blog V4 | R828D | `blog_v4_r828d` |
| RTL-SDR Blog V4 Lite | R828S | `blog_v4l_r828s` |
| Nooelec NESDR SMArt V5 | R820 family | `nooelec_smart_v5_r820t2` |
| Nooelec XTR | Elonics E4000 | `e4000_experimental` |

The driver selects the profile from the USB descriptors. You do not select a dongle in this receiver. A dongle that matches none of these profiles does not receive aircraft here. The driver adjusts manual gain while streaming on the Blog V3, Nooelec SMART V5 and Blog V4L. It briefly pauses reception and resets the sample buffer for the first gain setting, changes to or from tuner AGC, and gain changes on other profiles. The receiver excludes settling samples before measuring the new gain.

The **Receiver** page lists the attached tuner's positive gain steps. Fixed mode uses the nearest available step to the saved request. Fixed with monitoring also reports signal measurements and a suggested step. The gain scale marks the actual gain and the suggested step or automatic target. Automatic mode keeps the manual preference and starts at the step nearest 30 dB. It uses [readsb’s gain algorithm](https://github.com/wiedehopf/readsb/blob/e970d08b560a0d87dd515571865d07a401907f86/readsb.c#L853-L949). Every 19 buffers of 65,536 sample pairs (about 519 ms), it checks noise and loud signals. The first four observations use step multipliers of 8, 4, 2 and 1, even if some observations require no change. Message counts do not control gain. The **Receiver** page shows both noise inputs with their limits: a quiet channel has more than 5% of samples below the quiet level, and a noisy channel has less than 1% of samples below the high-noise level. Loud signals take priority, and a quiet channel does not raise the gain at once.

The receiver uses the P4 decoder’s accepted Mode S frames for sample skips and waits for confirmed gain changes before it resumes measurement. On 29-step tuners with automatic gain control (AGC), the top step enables tuner AGC. The API and history use 590 for this mode, not a measured gain of 59 dB. The API reports an unknown gain as null and a confirmed 0 dB as zero. The existing history format uses zero for both.

**The P4 opens the connection.** Enter the Ultrafeeder host's IPv4 address on the P4. You do not need a USB receiver on the Ultrafeeder host or a connector that polls the P4. Port `30004` is a Beast input. Port `30005` is an output.

If the receiver already runs this firmware, skip [first installation](#2-install-the-firmware). If Ultrafeeder already accepts Beast connections from your LAN, go to [network setup](#3-connect-the-receiver-to-the-network) or [Beast output](#4-send-messages-to-ultrafeeder).

## 1. Prepare Ultrafeeder

Use a stable LAN address for the Docker host. A DHCP reservation works well. This guide uses `192.168.1.50` as an example. Replace it with your host's address throughout. The receiver must be able to reach that address from the selected network. The C5 scans all channels for the saved network and ranks access points by signal strength. It prefers 5 GHz when its signal is within 10 dB of the strongest 2.4 GHz signal. If the saved Wi-Fi network is unavailable, the setup hotspot opens after 60 seconds offline.

At each Wi-Fi station start, the receiver requests `WIFI_PS_NONE` to disable modem sleep. In `/api/info`, `wifi_power_save` reports `before`, `requested` and `effective` for that start. A failed read returns `null` for that mode. `before_error`, `set_error` and `read_error` are ESP-IDF status codes (0 means success). The receiver still tries to connect if a power setting or read fails.

The receiver checks for another access point only after the current and smoothed signals stay below −75 dBm for 15 seconds or below −82 dBm for 5 seconds. It scans in the background before it disconnects. A handover requires a compatible alternative at −70 dBm or better, at least 10 dB stronger, that beats the current access point after band preference. The driver then ranks the network again without locking to an access point. This can briefly interrupt Beast output. The receiver waits two minutes after an unsuccessful check and five minutes after a successful switch before scanning again.

Use `/api/info` to check the connected access point (`bssid`), band, channel and signal. The `roaming` object reports the last scan, candidate, handover reason and counters since boot.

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

Already running this firmware? [Update over the network](#update-a-working-receiver) instead of erasing the receiver.

### Download firmware

Open [GitHub Releases](https://github.com/bradsjm/esp32-p4-adsb/releases). If no matching release exists, [build from source](#build-on-your-computer). Download `SHA256SUMS.txt` and **one** file from the same release:

| Purpose | File |
| --- | --- |
| First USB installation | `adsb-p4-nano-wifi6-db-install.bin` |
| Firmware tab update | `adsb-p4-nano-wifi6-db-ota.bin` |

Check the selected file in your download directory. For an update, replace `install` with `ota`. On macOS, use `shasum -a 256 -c -` instead of `sha256sum -c -`.

```sh
grep '  adsb-p4-nano-wifi6-db-install\.bin$' SHA256SUMS.txt | sha256sum -c -
```

Stop unless the selected filename shows `OK`. This check detects corruption, not replacement of both files.

### First USB installation from a release

Use only the **Waveshare ESP32-P4-NANO-WIFI6-DB** with a C5 running ESP-Hosted 2.12.9. Check the board markings and coprocessor firmware separately. The P4 chip ID does not identify the board. Disconnect the dongle. Connect the P4 with a USB data cable. Use [standalone esptool v5](https://github.com/espressif/esptool/releases) and replace `PORT` with the P4 serial port. Run each command separately. Stop on any error.

```sh
esptool --chip esp32p4 --port PORT flash-id
esptool --chip esp32p4 --port PORT get-security-info
```

Require P4 revision 3.1 through 3.99 and 16 MB detected flash. Stop if secure boot, flash encryption or download restrictions are active or uncertain.

Use a new, private directory for the backup. Protect it like a password. Copy the verified installation file there.

```sh
esptool --chip esp32p4 --port PORT read-flash 0 ALL factory.bin
esptool --chip esp32p4 --port PORT verify-flash 0 factory.bin
```

**WARNING: Stop unless you have a verified 16 MiB backup and a proven way to restore it.** The next commands erase the factory application and all settings. Writing the merged image alone leaves old data in the second application slot. Recheck the board and port before erasing.

```sh
esptool --chip esp32p4 --port PORT erase-flash
esptool --chip esp32p4 --port PORT write-flash 0 adsb-p4-nano-wifi6-db-install.bin
esptool --chip esp32p4 --port PORT verify-flash 0 adsb-p4-nano-wifi6-db-install.bin
```

Restart the board. Attach the antenna and dongle, then [connect to the network](#3-connect-the-receiver-to-the-network).

**Recovery only:** To replace the installation and all current settings with the same board's verified backup, use:

```sh
esptool --chip esp32p4 --port PORT write-flash 0 factory.bin
esptool --chip esp32p4 --port PORT verify-flash 0 factory.bin
```

### Build on your computer

Install Git, Bash, Bun, Node.js 22.12 or later and Docker. Start Docker. Run the command for your board from the repository root.

| Command | Hardware and network | Application image |
| --- | --- | --- |
| `./tools/build.sh c5` (default) | Waveshare ESP32-P4-NANO-WIFI6-DB, Ethernet or dual-band Wi-Fi | `firmware/build/adsb_p4.bin` |
| `./tools/build.sh c6` | Espressif ESP32-P4-Function-EV-Board v1.5.2, Ethernet or 2.4 GHz Wi-Fi | `firmware/build-c6/adsb_p4_ev_c6.bin` |
| `./tools/build.sh eth` | P4 with matching IP101 wiring, Ethernet only | `firmware/build-eth/adsb_p4_eth.bin` |
| `./tools/build.sh c5-wifi` | Same Waveshare board, dual-band Wi-Fi only | `firmware/build-c5-wifi/adsb_p4_c5_wifi.bin` |
| `./tools/build.sh c6-wifi` | Same Function EV board, 2.4 GHz Wi-Fi only | `firmware/build-c6-wifi/adsb_p4_ev_c6_wifi.bin` |

The script checks the RTL-SDR driver, builds the web interface and embeds it in the ESP-IDF 5.5.4 application. It does not flash the board or update coprocessor firmware. Only the default C5 profile on the Waveshare board is a release target. Other profiles are experimental. The new network startup behavior has not been verified on hardware.

Check the board revision, not just the radio model. Ethernet requires the RMII pin mapping in `firmware/main/network/network_eth.c`, IP101 at address 1, external clock on GPIO50 and PHY reset on GPIO51. All profiles expect active-low BOOT on GPIO35 and RESET on EN. GPIO35 also carries Ethernet transmit data.

### First wired installation from a source build

**Do not write `adsb_p4.bin` alone to a factory board.** The factory partition layout differs from this firmware's two application slots. Always write the complete manifest from one profile build. Never mix files from different builds, and never install a different profile's image over the air. Verify the board revision and flash size before you continue. Wi-Fi builds also require ESP-Hosted slave firmware 2.12.9.

1. Connect the P4 to your computer with a USB data cable. Identify the P4 serial port.
2. Back up the entire flash and verify that you can restore it. Stop if you cannot verify the backup.
3. For a factory conversion, start with clean nonvolatile settings and an empty second application slot. The normal flash command does not erase unused regions. **A full erase removes the factory application and all settings.** Only erase after you verify the backup and target device.
4. Use the ESP-IDF 5.5.4 `esptool.py` on the computer connected to the board. Replace `PORT` with the P4 serial port. Run the command from the selected profile's build directory so the paths in `flash_args` resolve. Use only files from the application image directory in the table.

```sh
cd firmware/<profile-build-dir> && esptool.py --chip esp32p4 --port PORT --baud 460800 write_flash @flash_args
```

Replace `<profile-build-dir>` with the directory name from the table, for example `build-c6-wifi`. The `flash_args` file must come from that same build. The `&&` chain stops the flash if the directory change fails.

The generated `flash_args` specifies the bootloader, partition table, initial OTA data and application. Check the offsets against `flasher_args.json` from the same build. Do not reuse offsets from the factory firmware.

Connect the antenna to the dongle and plug the dongle into the board's USB-A port. Restart the P4 if it does not start automatically. You can configure Wi-Fi without the dongle, but you need it to receive aircraft.

## 3. Connect the receiver to the network

On dual boards the receiver checks for a live Ethernet link for up to five seconds after the BOOT check. Connect the cable to a powered switch before startup. A live link selects Ethernet even if DHCP fails. Otherwise the receiver starts Wi-Fi. **Restart to change networks.** Plugging or unplugging a cable later does not switch between Ethernet and Wi-Fi. An Ethernet boot accepts a restored link. The Ethernet-only profile also accepts a cable connected after startup.

### Ethernet

1. Connect an Ethernet cable between the board's RJ45 port and a network with a DHCP server.
2. Find the receiver's address in the router's DHCP leases, or open `http://adsb-p4-XXXX.local/` where `XXXX` is the last four digits of the Ethernet MAC address. The serial log prints the assigned address.
3. Open the web interface and select **Network → Device name** to change the device name or hostname. The name applies immediately. The hostname applies after you restart the receiver.

The first Ethernet boot uses DHCP and opens the dashboard without Wi-Fi setup or a hotspot. Without a lease, reception can start but the network is unavailable. The Ethernet-only profile requires DHCP for first access.

On a dual board, use **Network → Wi-Fi settings** to save a network name and a new password, or select **Open network**. On C5, save the band separately. The receiver does not scan, test the credentials or interrupt Ethernet. Disconnect the cable and restart to use Wi-Fi. Connect the cable and restart to return to Ethernet. Both settings remain saved.

### Fixed Ethernet address

Open **Network → Ethernet address → Change address**. Select **Fixed address**, enter the address and subnet mask, and select **Save**. For example, on a network with a DHCP pool of 192.168.1.100–192.168.1.200, use an unused address such as 192.168.1.60, mask 255.255.255.0 and gateway 192.168.1.1. The receiver uses the gateway for DNS. If the gateway does not provide DNS or the network cannot reach a time server, history may lack UTC timestamps. Leave the gateway blank on an isolated network.

The saved address takes effect on the next Ethernet startup, without a trial or automatic rollback. Wi-Fi always uses DHCP. To remove the fixed address, select **DHCP** and save. Restart from **Diagnostics → Restart receiver** or reset the board. Open the saved address or check the router's DHCP leases.

On a dual board you can disconnect Ethernet, restart and correct the address from Wi-Fi. The automatic setup hotspot also offers **Ethernet address** before Wi-Fi setup. You can save a fixed address there, connect the cable and reset without entering Wi-Fi credentials.

### Temporary network setup

1. Leave BOOT released. Tap RESET and release it.
2. During the first two seconds of application startup, press BOOT for one second and release it. The serial log shows the start of the window. **Do not press BOOT during reset, programming, firmware updates or Ethernet operation.** If the downloader starts or BOOT stays low for four seconds, release BOOT and tap RESET. Ethernet cannot start with BOOT held.
3. On Wi-Fi-capable boards, join the `ADSB-P4-XXXX` hotspot with password `987654321` and open <http://192.168.254.1/>. Even with a cable connected, only the hotspot runs. Save each change separately. The station does not connect or test the credentials. On Ethernet-only boards the same gesture temporarily selects DHCP. Find the receiver in the router's leases.
4. Restart without pressing BOOT to leave temporary setup. If you save nothing, the receiver uses the previous settings. This is not firmware recovery. Trial and recovery boots ignore the gesture.

If an Ethernet-only board has a fixed address and no DHCP server, read the address and mask from the serial log with a live link. Isolate the board and connect a computer directly. Give the computer a different usable address in that subnet. Open the receiver's address, save DHCP, then reconnect to a DHCP network and restart.

### Wi-Fi builds

1. Join the receiver's `ADSB-P4-XXXX` hotspot with the default password `987654321`. Stay connected even if your phone reports no internet access.
2. Open <http://192.168.254.1/> if the setup page does not appear.
3. Enter a device name and a hostname, for example `adsb-p4`. Select **Next**.
4. Select your **Wi-Fi** network, enter its password and select **Connect**. The receiver joins 2.4 GHz or 5 GHz automatically. C6 boards have 2.4 GHz only, so a 5 GHz-only network cannot join there. After the station connects, the setup hotspot may move to the station channel or disappear.
5. Join the selected network on your phone or computer. Open `http://adsb-p4.local/` using the hostname you chose. If `.local` does not resolve, use the receiver's address from your router's DHCP leases.
6. Select **Confirm network** within **three minutes**. Otherwise the receiver restores the previous settings.

If the receiver cannot join the network, try the setup hotspot again after 30 seconds. Check the network name and password. On C6 builds, use a 2.4 GHz network.

### Choose a Wi-Fi band and check the connection

On a dual-band receiver, open **Network → Wi-Fi settings** after initial setup. **Automatic** prefers 5 GHz when its signal is within 10 dB of the strongest 2.4 GHz signal. A preferred band gets the first 15 seconds to connect before the receiver tries either band. An exclusive mode cannot use the other band, even if the signal is weak.

Changing the band while Wi-Fi is active interrupts Beast output. Reconnect without entering the password again. Open the receiver at its `.local` name or new IP address and confirm within three minutes. If you cannot confirm, the receiver restores the previous mode. If an access point later stops providing the saved band, join the setup hotspot and select **Automatic**. In **5 GHz only** mode, the receiver alternates between one minute of station retries and three minutes of hotspot access because the hotspot uses 2.4 GHz.

**Wi-Fi link** shows the signal, its range and the gateway measurements. **Connection details** shows the access point address (BSSID). The receiver pings the gateway every five seconds. The five-minute window starts again on a new connection. Latency is the mean round-trip time. Variation is the mean absolute change between successive replies. A gateway can block pings, so no replies alone do not indicate a Wi-Fi failure.

**Wi-Fi signal history** shows the signal at the end of each interval from the SD card. A gap means that the receiver had no Wi-Fi connection or no usable record.

Under **Output now**, compare the send rate, expired records and the longest delay from enqueue to local TCP socket acceptance. The browser averages the send rate over about ten seconds. Do not compare it with **Messages**, because Beast records can include Mode A/C and experimental replies. The delay does not measure arrival at Ultrafeeder. A strong Wi-Fi signal does not rule out congestion or a slow receiving host.

**Records lost** lists the losses since restart by cause. **Not connected** counts records decoded while the output had no connection, for example during startup. **Connections and queue** shows the last disconnect and the queue depth.

## 4. Send messages to Ultrafeeder

Open the **receiver's** web interface, not the Ultrafeeder map. Select **Network → Beast output**.

| Setting | Example | What to enter |
| --- | --- | --- |
| Server IPv4 address | `192.168.1.50` | Docker host's LAN IPv4 address, without `http://`, a port or a path |
| TCP port | `30004` | Host port published for Beast input |
| Forward messages | On | Enable the outgoing stream |

Select **Save**. The receiver saves the destination and forwarding state for the next boot. Saving the settings does not prove that the connection succeeded.

## 5. Verify reception from antenna to map

1. On the P4, open **Receiver**. Check that the USB device is attached and the profile identifies your dongle in [Supported RTL-SDR dongles](#supported-rtl-sdr-dongles). Leave gain and decoder settings at their defaults for the first check.
2. Open **Overview**. **Signal path** shows the state of the radio, decoder, network and Beast output. With nearby traffic, **Messages** should rise above zero.
3. Check that **Beast output** shows **Sent in last 10 s** while messages arrive. **Connected** means that the TCP connection is open but the page observed no recent send. Neither state proves that the map received the data. **Records expired** or **Delayed** describes the last five minutes, so it can remain after the output recovers.
4. Open the Ultrafeeder map. Look for fresh aircraft updates. Not every Mode S message contains a position. If you have other inputs, map activity alone does not verify this P4.

Overview counts an aircraft after two valid DF17 messages from its address in the same minute of decoded samples. Gain changes do not restart the count or the message rates. The receiver excludes settling samples. A stream restart or sample loss starts a new window.

**Live trend** shows the message rate for the last two minutes. Each point is an average of about ten seconds, so wait at least that long after you move the antenna or change the gain. The line breaks when readings are missing and starts again after a sample loss or a stream restart. The browser keeps this trend only while the page is open.

**Message history** shows the average rate and the gain at the end of each interval from the SD card. Select an interval by pointer, touch, slider or the **Previous** and **Next** buttons. A gap means that no usable record exists. A short bar at the baseline means zero messages. Times use the browser's time zone. Records written before the receiver synchronized its clock show the boot number and uptime instead. The range above the chart compares the current rate with the last 60 intervals.

When readings are paused, delayed or disconnected, the page shows the age of the last reading in the header.

Message history records the Beast state at the end of each interval. The CSV `feed` column uses 1 for connected, 2 for disabled and 3 for enabled but disconnected. Older records use 0 when there was no connection and the setting was unknown. Only 3 marks a disconnection on the chart.

### Troubleshooting

| Symptom | What to check |
| --- | --- |
| No networks appear | Check coverage at the antenna site. Enter the name manually for a hidden network. On C6 builds, only 2.4 GHz networks can join. |
| **Waiting for samples** | Check the USB-A connection, dongle profile and receiver power before changing Docker settings. |
| Messages stay at zero | Check the antenna, cable and local traffic. A TCP connection cannot supply missing radio data. |
| **Connecting** | Verify the Docker host IP, published TCP port and firewall. Guest Wi-Fi isolation can block access to LAN devices. |
| Records increase but the map is empty | Check the map URL and Ultrafeeder logs. Verify the antenna coordinates and allow time for aircraft position reports. |

For a bridge-networked service, run `docker compose port ultrafeeder 30004` in the Compose directory to see the published address. A binding to `127.0.0.1` is not reachable from the P4. Use `docker compose logs --tail=100 ultrafeeder` to check startup and input errors.

## Monitor the receiver with Prometheus

The endpoint is off by default. On a trusted LAN, open **Network → Monitoring**, turn on **Prometheus endpoint** and select **Save**. The setting applies immediately and survives a restart. Anyone who can reach the receiver on the LAN can read the metrics without a password. Do not expose the receiver to the internet.

### Configure the scrape job

Copy the endpoint URL from **Monitoring**. For example, `http://192.168.1.60/metrics` translates to target `192.168.1.60:80` and path `/metrics`. Use the receiver's LAN address, not the Ultrafeeder host's address. Reserve it in DHCP so it does not change.

Add the following configuration to `prometheus.yml`. If the file already contains `scrape_configs:`, append only the list item starting with `- job_name:`. Align it with the other jobs. Replace `192.168.1.60` with your receiver's IP address.

```yaml
scrape_configs:
  - job_name: adsb_receiver
    scrape_interval: 15s
    scrape_timeout: 5s
    metrics_path: /metrics
    static_configs:
      - targets: ['192.168.1.60:80']
```

### Verify collection

From the Prometheus host, check the configuration and the receiver's response. Use your configuration file path and endpoint URL:

```bash
set -o pipefail
promtool check config prometheus.yml
curl -fsS http://192.168.1.60/metrics | promtool check metrics
```

If both checks pass, reload Prometheus. Open **Status → Targets** and find `adsb_receiver`. After the first scrape, its state should be **UP**. You can also run `up{job="adsb_receiver"}` and check for a value of `1`.

If the target is **DOWN**, check the last scrape error. For HTTP 404, verify that monitoring is enabled and the receiver is on its confirmed LAN, outside recovery mode. For a timeout, check that the Prometheus host or container can reach the receiver on TCP port 80.

### Check receiver health

A successful scrape confirms that Prometheus can read the endpoint. The receiver still serves metrics when reception fails. Use these PromQL queries to check the signal path:

| PromQL | What to check |
|---|---|
| `adsb_health_state == 1` | The active state is `starting`, `waiting`, `running`, `degraded` or `recovering`. A healthy receiver can be `waiting` without a radio. |
| `adsb_radio_present` and `adsb_decoder_active` | Both should be 1 during reception, even with no aircraft in range. |
| `rate(adsb_messages_total[5m])` | Validated messages per second over five minutes. |
| `increase(adsb_decoder_dropped_blocks_total[5m])` | Blocks dropped because the decoder queue was full. |
| `adsb_beast_enabled == 1 and adsb_beast_connected == 0` | Beast output is enabled but disconnected. |
| `increase(adsb_beast_records_lost_total[5m])` | Records lost before the socket accepted them. A successful send does not confirm delivery to the map. |

Counters start at zero after a reboot. Radio and Beast counters can also wrap at 32 bits. Use `rate` or `increase` on each receiver before aggregating. The endpoint omits unavailable measurements, including gain during tuner AGC and Wi-Fi readings on Ethernet.

## Update a working receiver

Use over-the-air (OTA) updates only after the wired installation with the two-slot layout. If Ethernet address changes are pending, restart first. Keep the Ethernet connection unchanged throughout installation, confirmation or restore.

**Upgrading older Wi-Fi-only firmware to the dual profile with the same project name:** unplug Ethernet before uploading. Leave it unplugged through confirmation. Otherwise the new image can select Ethernet, the browser or script can lose the original address and the trial can roll back. Reconnect Ethernet and restart after confirmation. Older images ignore the saved Ethernet key and may use another network or DHCP on restore.

1. [Download and verify](#download-firmware) `adsb-p4-nano-wifi6-db-ota.bin` for the supported board. Never upload `-install.bin`.
2. Open **Firmware** on the receiver. Select the verified file under **Application image (.bin)**.
3. Select **Install firmware**. Keep the page open through the **Upload**, **Restart**, **Verify** and **Confirm** steps. A completed upload does not mean that the update succeeded.
4. Check the version and build date under **Running firmware**. On **Overview**, check that **Beast output** shows **Sent in last 10 s** again.

To return to the previous firmware, select **Restore previous firmware**. The page shows its version and build date. To return to the newer firmware, upload it again.

For a source build, select the same profile's application instead. To update from the command line, install `curl` and `jq`. From the repository root, replace `HOST` with the **P4's** hostname or IP address, not the Ultrafeeder host.

```sh
./tools/ota.sh HOST path/to/verified-ota.bin
```

The script uploads `firmware/build/adsb_p4.bin` by default and confirms the trial image after the receiver reports the expected image in the new slot and signals readiness. For an experimental profile, pass its image explicitly, for example `./tools/ota.sh HOST firmware/build-c6/adsb_p4_ev_c6.bin`. Upload only an image built for the same profile as the running firmware. The receiver rejects other images before it touches flash. After the restart, check that **Records sent** increases again.

### Diagnose a startup or trial rollback

Open `/api/startup` on a build with startup diagnostics. The response shows the current startup, the previous recorded boot and the most recent earlier trial. Compare `elf_sha256` and `boot_id` to distinguish builds and restarts. A trial record means the image started in trial mode, not that it failed.

- `first_ms` gives the first observation of each milestone in milliseconds since boot. An absent milestone was not observed by the checkpoint.
- On Wi-Fi builds, compare station starts, stops, connect calls and `associated` with the access point log. `last_bssid` and `last_channel` come from the station event, before DHCP.
- On Wi-Fi builds, `got_ip` means the host received an IPv4 address. `lease_check` shows the latest verification step. `verified` means the address, SSID and lease generation passed the station check.
- `http_ticks` counts local server probes. `info_request` means a request reached the status handler, not that the client received a reply. `trial_ready` means the device met the confirmation criteria.
- `health_reason` identifies the service at the checkpoint: 0 no reported fault, 1 acquisition, 2 decoder, 3 sender, 4 network, 5 HTTP, 6 USB disabled, 7 unsupported radio, 8 manual restart. A zero alone does not prove readiness.

Ethernet boots do not record station or address milestones. On these boots, `lease_check: "not_checked"` does not indicate a DHCP failure.

The receiver saves trial identity before radio startup and takes checkpoints near 10 and 45 seconds, then at 165 seconds if still in trial. `saved_ms` identifies the latest successful write this boot. A nonzero `storage_error` indicates incomplete diagnostics. If storage fails, the receiver continues to collect startup events in RAM. It leaves unreadable records intact. The last checkpoint can precede the failure. The records use a separate key in nonvolatile storage, not the SD card. Older firmware cannot display them after rollback. The next diagnostic build can read the prior trial. Builds without this feature cannot record evidence retroactively.

## Maintainer release checks

### Automated checks

Pull requests and pushes to `main` build all profiles. Only C5 produces a release package. From a clean checkout, use Python 3.10 or later and the source build prerequisites. Replace `v0.17.0` with `v` followed by `PROJECT_VER` from `firmware/CMakeLists.txt`.

```sh
python3 tools/release.py v0.17.0
(cd firmware/build/release && sha256sum -c SHA256SUMS.txt)
```

A matching version tag triggers a **draft**, not publication. The workflow checks the application identity, flash layout and merged bytes. It does not verify hardware or distribution rights.

### Before manual publication

1. Download the draft assets. Verify all three hashes. Extract `adsb-p4-source.tar.gz`, not GitHub's automatic source archive.
2. Follow `third-party/SOURCES.txt` to rebuild and compare the patched driver. Check the lockfiles, component sources, notices and redistribution rights. Resolve missing materials before publication. Confirm that the Firmware tab links to the source for that version.
3. Obtain explicit approval for a spare 16 MB NANO-WIFI6-DB and each destructive test. Prove factory backup restoration and boot on that board.
4. Start with a populated second slot. Follow the release USB procedure, including full erase. Read back slot 1 before OTA. Require exactly 6 MiB of `0xff`:

   ```sh
   esptool --chip esp32p4 --port PORT read-flash 0x830000 0x600000 slot1.bin
   python3 -c 'from pathlib import Path; import sys; sys.exit(Path("slot1.bin").read_bytes() != b"\xff" * 0x600000)'
   ```

5. Check Wi-Fi setup, Blog V3 reception and Beast output. Test the draft OTA image from a previous valid build. Check the new slot and confirmation. On a separate trial, withhold confirmation and verify automatic rollback after the trial timeout.
6. Withhold failed drafts. Restore the verified backup only with approval. After publication approval, publish only the tested draft bytes. Download them again and compare hashes with the tested files.

### Qualify browser installation separately

Before adding GitHub Pages, test a disposable HTTPS or localhost page on the same approved NANO board and USB bridge. Pin the ESP Web Tools version under test. Use one merged installation image at offset `0` for `ESP32-P4`. Set `new_install_improv_wait_time` to `0` and omit `new_install_prompt_erase`. Require a verified backup and explicit erase confirmation. Check cancellation, full erase with slot 1 readback, write, reset and setup in desktop Chrome or Edge. Do not offer browser installation unless these checks pass. A later Pages workflow must fetch the explicit published tag, verify the hashes and serve the same image without rebuilding.

## Decoder performance

At 2.4 million sample pairs per second, the receiver gets a 16 KiB block every 3,413 µs. Core 1 uses ESP32-P4 vector instructions to convert magnitudes, scan for preambles, count clipped samples and sum gain-measurement windows. Core 0 handles USB, networking and the web interface.

In a live 400 MHz run with decoder mask 51 and readsb automatic gain (over 108,000 blocks), processing averaged 720 µs of elapsed time per block (21% of the interval), including 244 µs for gain measurement. The receiver reported no dropped blocks, gaps, USB errors or overruns and a peak queue depth of 2. Live elapsed times include time when the decoder waits for the CPU.

## Source layout

- `firmware/main/` is one ESP-IDF component. `app_main.c` starts the receiver. Subdirectories group acquisition and gain control, decoding, output, history, networking, web services and system management.
- `firmware/patches/esp_rtl_sdr/receiver.patch` contains the receiver changes for `esp-rtl-sdr` v0.99. Do not edit the generated driver in `firmware/components/`.
- `ui/` contains the Preact interface. Run `bun install --frozen-lockfile` and `bun run build` there to check and package the UI separately.
- `tools/` contains the build and update scripts.

## License

This project is licensed under the GNU Affero General Public License version 3. See [LICENSE](LICENSE) for the full text.

Third-party components keep their own licenses. See the license files in their directories, such as `firmware/components/esp_rtl_sdr/LICENSE` and the managed components under `firmware/managed_components/`. The Lucide icons embedded in `ui/src/icons.ts` keep their ISC terms, as stated in that file.
