#!/usr/bin/env bash
set -euo pipefail
# Accept a hostname or an IPv4 address with an optional test port.
base="http://${1:?Usage: ota.sh HOST [application.bin]}"
# Default to the production application, never the merged flash image.
image=${2:-"$(dirname "$0")/../firmware/build/adsb_p4.bin"}
# The IDF descriptor starts at byte 32 and app_elf_sha256 at descriptor byte 144.
sha=$(od -An -v -tx1 -j176 -N32 "$image" | tr -d ' \n')
[[ ${#sha} == 64 ]] || { echo 'Incomplete application descriptor' >&2; exit 1; }
# Keep each reconnect attempt bounded.
info() { curl -fs --max-time 4 "$base/api/info"; }
# Bind confirmation to both the image and the newly selected slot.
before=$(info)
slot=$(jq -er 'select(.valid and (.trial == false)) | .running' <<<"$before")
curl -fsS --max-time 190 -H 'OTA-Type: ota_fw' --data-binary "@$image" "$base/ota" | jq -e '.ok == true' >/dev/null
# Leave enough time for the device to roll back on its own.
end=$((SECONDS + 175))
echo 'Waiting for the trial firmware…'
while (( SECONDS < end )); do
    sleep 2
    # The old server can still respond briefly before reboot.
    status=$(info) || continue
    jq -e --arg sha "$sha" --arg old "$slot" '.running != $old and .elf_sha256 == $sha and .trial and .ready' <<<"$status" >/dev/null || continue
    curl -fsS --max-time 5 --data-binary "$sha" "$base/api/ota/confirm" | jq -e '.ok == true' >/dev/null
    info | jq -er --arg sha "$sha" --arg old "$slot" 'select(.running != $old and .elf_sha256 == $sha and .valid and (.trial == false)) | "Confirmed \(.version) on \(.running)"'
    exit 0
done
echo 'Trial not confirmed. Check the running slot and network connection.' >&2
exit 1
