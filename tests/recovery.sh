#!/usr/bin/env bash
# Exercise OTA dispatch and hotspot recovery against the actual production handlers.
# Neither the build nor driver tests catch query-triggered rollback or lost setup access.
set -euo pipefail
cd "$(dirname "$0")/.."
build=$(mktemp -d ./tests/recovery.XXXXXXXX)
trap 'rm -rf "$build"' EXIT
awk '/^enum \{ BAND_AUTO/; /^#define BAND_PREFER_US/; /^(static (int active_band|bool band_prefers|bool band_allowed|void restrict_scan|void defer_mode)|esp_err_t network_scan|void network_wifi_tick)\(/, /^}/' firmware/main/network/network_wifi.c > "$build/wifi.inc"
awk '/^esp_err_t ota_request\(/, /^}/' firmware/main/web/ota.c > "$build/ota.inc"
cc -std=c11 -Wall -Werror -I"$build" tests/recovery.c -o "$build/check"
"$build/check"
