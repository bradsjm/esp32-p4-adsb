#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
# Keep the qualified USB driver local to this build, with only the V3 probe and sequence fixes.
revision=f24844cf579fab1b74137edc80901f1c502cc478
driver=firmware/components/esp_rtl_sdr
patchfile=$PWD/firmware/rtl2832.patch
if [[ ! -e $driver ]]; then
  mkdir -p firmware/components
  tmp=$(mktemp -d firmware/components/.rtl.XXXXXXXX)
  trap 'rm -rf -- "$tmp"' EXIT
  git -c advice.detachedHead=false clone --quiet --depth 1 --branch v0.99 https://github.com/hardcoreerik/esp-rtl-sdr.git "$tmp"
  [[ $(git -C "$tmp" rev-parse HEAD) == "$revision" ]] || { echo 'Unexpected RTL-SDR revision' >&2; exit 1; }
  git -C "$tmp" apply "$patchfile"
  mv "$tmp" "$driver"
  trap - EXIT
fi
# Compare the patched source byte for byte and reject other checkout changes.
tmp=$(mktemp -d firmware/components/.verify.XXXXXXXX)
trap 'rm -rf -- "$tmp"' EXIT
index=$PWD/$tmp/index
if [[ $(git -C "$driver" rev-parse HEAD) != "$revision" ||
      $(git -C "$driver" status --porcelain --untracked-files=all) != ' M src/esp_rtl_sdr.cpp' ]] ||
   ! GIT_INDEX_FILE="$index" git -C "$driver" read-tree HEAD ||
   ! GIT_INDEX_FILE="$index" git -C "$driver" apply --cached "$patchfile" ||
   ! GIT_INDEX_FILE="$index" git -C "$driver" diff --quiet; then
  echo "Unexpected RTL-SDR checkout or patch in $driver" >&2
  exit 1
fi
rm -rf -- "$tmp"
trap - EXIT
(cd ui && bun install --frozen-lockfile && bun run build)
docker run --rm --user "$(id -u):$(id -g)" -e HOME=/tmp -e IDF_COMPONENT_CHECK_NEW_VERSION=0 -e IDF_TARGET=esp32p4 \
  -v "$PWD/components/autogain:/components/autogain:ro" -v "$PWD/firmware:/project" -v "$PWD/ui/dist:/ui:ro" -w /project espressif/idf:v5.5.4 idf.py build
