# ADS-B receiver

The ESP32-P4 runs one ESP-IDF application. It receives aircraft broadcasts through an RTL-SDR, decodes messages and serves an embedded Preact UI. See [README.md](README.md) for hardware and installation requirements.

## Where to make changes

- Start at `firmware/main/app_main.c` to trace startup. Keep C sources and headers together in the subsystem that owns them. Register new sources explicitly in `firmware/main/CMakeLists.txt`.
- Keep Preact components in `ui/src/components/`. For API changes, check both the firmware handler in `firmware/main/web/` and the client in `ui/src/api.ts`.
- The recovery page is separate from the Preact UI. Edit `firmware/main/web/recovery.html` for recovery mode.
- Change the RTL-SDR driver through `firmware/patches/esp_rtl_sdr/receiver.patch`. `tools/build.sh` checks the result against the pinned upstream revision.
- If driver verification fails, inspect the checkout before replacing anything. Do not discard local changes in `firmware/components/esp_rtl_sdr/`.

## Verify changes

Run commands from the repository root. Use Git, Bash, Bun, Node.js 22.12 or later and Docker.

- For UI changes, run `(cd ui && bun install --frozen-lockfile && bun run build)`. This checks TypeScript and packages `ui/dist/index.html.gz`.
- For firmware, driver or integration changes, start Docker and run `./tools/build.sh`. This includes the UI check and embeds the compressed page in `firmware/build/adsb_p4.bin`. A separate UI build is unnecessary.
- For shell changes, run `bash -n tools/build.sh && bash -n tools/ota.sh`. This checks syntax only.

Do not commit generated builds, managed dependencies or local settings. Report which checks ran and which device behavior remains unverified. A successful build does not verify reception, Wi-Fi or update rollback.

## Release commits

Use Conventional Commits for pull request titles. Release Please reads the squash commits on `main`:

- `fix:` and `fix(deps):` trigger a patch release.
- `feat:` triggers a minor release.
- `feat!:` or a `BREAKING CHANGE:` footer triggers a major release.
- `docs:` and `chore:` do not trigger a release on their own.

Do not push release tags manually.

## Device access

Do not flash a board or run `tools/ota.sh` without explicit approval for the target device. The update script uploads and confirms firmware. It is not a validation command. Never install the application alone on the factory partition layout.
