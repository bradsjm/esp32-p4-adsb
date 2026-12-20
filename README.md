# ADS-B receiver for Ultrafeeder

Use a Waveshare ESP32-P4-NANO-WIFI6-DB and an RTL-SDR Blog V3 to receive aircraft broadcasts at 1090 MHz. The P4 decodes the radio signal and sends Mode S and ADS-B messages over Wi-Fi. [Ultrafeeder](https://github.com/sdr-enthusiasts/docker-adsb-ultrafeeder) runs on a separate host and displays aircraft on its map.

```text
1090 MHz antenna → RTL-SDR Blog V3 → P4 USB-A → 5 GHz Wi-Fi → Ultrafeeder
                                             Beast over TCP → port 30004
```

**The P4 opens the connection.** Enter the Ultrafeeder host's IPv4 address on the P4. You do not need a USB receiver on the Ultrafeeder host or a connector that polls the P4. Port `30004` is a Beast input. Port `30005` is an output.

If the receiver already runs this firmware, skip [first installation](#2-install-the-firmware). If Ultrafeeder already accepts Beast connections from your LAN, go to [Wi-Fi setup](#3-connect-the-receiver-to-wi-fi) or [Beast output](#4-send-messages-to-ultrafeeder).

## 1. Prepare Ultrafeeder

Use a stable LAN address for the Docker host. A DHCP reservation works well. This guide uses `192.168.1.50` as an example. Replace it with your host's address throughout. The receiver must be able to reach that address from its **5 GHz Wi-Fi** network.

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
./tools/build.sh
```

The script checks the RTL-SDR driver, builds the web interface and embeds it in the ESP-IDF 5.5.4 application. The build produces `firmware/build/adsb_p4.bin` and the files for wired installation. It does not flash the board or update the C5 Wi-Fi firmware.

### First wired installation

**Do not write `adsb_p4.bin` alone to a factory board.** The factory partition layout differs from this firmware's two application slots. Verify the board revision, 16 MiB flash and ESP-Hosted C5 firmware 2.12.9 before you continue.

1. Connect the P4 to your computer with a USB data cable. Identify the P4 serial port.
2. Back up the entire flash and verify that you can restore it. Stop if you cannot verify the backup.
3. For a factory conversion, start with clean nonvolatile settings and an empty second application slot. The normal flash command does not erase unused regions. **A full erase removes the factory application and all settings.** Only erase after you verify the backup and target device.
4. Use the ESP-IDF 5.5.4 `esptool.py` on the computer connected to the board. Replace `PORT` with the P4 serial port. Run the command from `firmware/build` so the paths in `flash_args` resolve.

```sh
cd firmware/build
esptool.py --chip esp32p4 --port PORT --baud 460800 write_flash @flash_args
```

The generated `flash_args` specifies the bootloader, partition table, initial OTA data and application. Check the offsets against `flasher_args.json` from the same build. Do not reuse offsets from the factory firmware.

Connect the antenna to the Blog V3 and plug the dongle into the board's USB-A port. Restart the P4 if it does not start automatically. You can configure Wi-Fi without the dongle, but you need it to receive aircraft.

## 3. Connect the receiver to Wi-Fi

1. Join the receiver's `ADSB-P4-XXXX` hotspot with the default password `987654321`. Stay connected even if your phone reports no internet access.
2. Open <http://192.168.254.1/> if the setup page does not appear.
3. Enter a device name and a hostname, for example `adsb-p4`. Select **Next**.
4. Select your **5 GHz** network, enter its password and select **Connect**. The setup hotspot can appear on 2.4 GHz, but the receiver needs 5 GHz for normal operation.
5. Join the selected network on your phone or computer. Open `http://adsb-p4.local/` using the hostname you chose. If `.local` does not resolve, use the receiver's address from your router's DHCP leases.
6. Select **Confirm network** within **three minutes**. Otherwise the receiver restores the previous settings.

If the receiver cannot join the network, try the setup hotspot again after 30 seconds. Check the network name, password and 5 GHz coverage.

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
| No 5 GHz networks appear | Check coverage at the antenna site. A 2.4 GHz-only network cannot complete setup. |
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

The script uploads `firmware/build/adsb_p4.bin` and confirms the trial image after the receiver reports the expected image in the new slot and signals readiness. After the restart, check that **Records sent** increases again.

## Source layout

- `firmware/main/` is one ESP-IDF component. `app_main.c` starts the receiver. Subdirectories group acquisition and gain control, decoding, output, history, networking, web services and system management.
- `firmware/patches/esp_rtl_sdr/` contains the ordered patches for `esp-rtl-sdr` v0.99. The build uses `legacy/` only to recognize an older checkout. Do not edit the generated driver in `firmware/components/`.
- `ui/` contains the Preact interface. Run `bun install --frozen-lockfile` and `bun run build` there to check and package the UI separately.
- `tools/` contains the build and update scripts.
