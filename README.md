# ADS-B receiver

This firmware receives 1090 MHz aircraft broadcasts with an RTL-SDR Blog V3 connected to the USB-A port of a Waveshare ESP32-P4-NANO-WIFI6-DB. The P4 decodes messages, serves a web interface and sends Beast data to configured feeds.

## Build

Install Git, Bash, Bun, Node.js 22.12 or later and Docker. Start Docker and run this command from the repository root:

```sh
./tools/build.sh
```

The script checks the RTL-SDR driver, builds the web interface and embeds it in the ESP-IDF 5.5.4 application. The output is `firmware/build/adsb_p4.bin`. The build does not update the C5 Wi-Fi firmware.

## First installation

**Do not flash the application alone onto the factory partition layout.** Verify the board revision, 16 MiB flash and ESP-Hosted C5 firmware 2.12.9. Make a full flash backup and verify that you can restore it before you replace the partition table.

Use a wired connection for the first installation. Use the files and offsets in `firmware/build/flasher_args.json` to install the bootloader, partition table, initial OTA data and application together. Start with clean management NVS (nonvolatile settings) and an empty second application slot. Do not reuse settings from the factory layout.

Join `ADSB-P4-XXXX` with the default setup password `987654321`. Open <http://192.168.254.1/> and configure Wi-Fi. Use the receiver's web interface to set gain, decoder options and Beast output.

## Over-the-air updates

Use this command only on a receiver that already runs this firmware with the two-slot partition layout. Install `curl` and `jq`. Replace `HOST` with the receiver's hostname or IP address.

```sh
./tools/ota.sh HOST
```

The script uploads `firmware/build/adsb_p4.bin` and confirms the trial image after the receiver reports the expected image in the new slot and signals readiness.

## Source layout

- `firmware/main/` is one ESP-IDF component. `app_main.c` starts the receiver. Subdirectories group acquisition and gain control, decoding, output, history, networking, web services and system management.
- `firmware/patches/esp_rtl_sdr/` contains the ordered patches for `esp-rtl-sdr` v0.99. The build uses `legacy/` only to recognize an older checkout. Do not edit the generated driver in `firmware/components/`.
- `ui/` contains the Preact interface. Run `bun install --frozen-lockfile` and `bun run build` there to check and package the UI separately.
- `tools/` contains the build and update scripts.
