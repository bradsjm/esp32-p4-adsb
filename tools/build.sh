#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
# Select one board profile. The default preserves the existing C5 build.
board=${1:-c5}
if [[ $# -gt 1 || ($board != c5 && $board != c6 && $board != eth) ]]; then
  echo "Usage: $0 [c5|c6|eth]" >&2
  exit 1
fi
case $board in
  c5) build_dir=build ;;
  c6) build_dir=build-c6 ;;
  eth) build_dir=build-eth ;;
esac
mkdir -p "firmware/$build_dir"
# Keep the qualified USB driver local to this build, with the qualified V3 live tuner path.
revision=f24844cf579fab1b74137edc80901f1c502cc478
driver=firmware/components/esp_rtl_sdr
# Apply the four driver patches in order before checking older builds.
patch_dir="$PWD/firmware/patches/esp_rtl_sdr"
patches=("$patch_dir/0001-live-gain.patch" "$patch_dir/0002-continuous-gain.patch"
         "$patch_dir/0003-live-stream.patch" "$patch_dir/0004-recovery.patch")
if [[ ! -e $driver ]]; then
  mkdir -p firmware/components
  tmp=$(mktemp -d firmware/components/.rtl.XXXXXXXX)
  trap 'rm -rf -- "$tmp"' EXIT
  git -c advice.detachedHead=false clone --quiet --depth 1 --branch v0.99 https://github.com/hardcoreerik/esp-rtl-sdr.git "$tmp"
  [[ $(git -C "$tmp" rev-parse HEAD) == "$revision" ]] || { echo 'Unexpected RTL-SDR revision' >&2; exit 1; }
  for patch in "${patches[@]}"; do git -C "$tmp" apply "$patch"; done
  mv "$tmp" "$driver"
  trap - EXIT
fi
# Compare the patched source byte for byte and reject other checkout changes.
tmp=$(mktemp -d firmware/components/.verify.XXXXXXXX)
trap 'rm -rf -- "$tmp"' EXIT
index=$PWD/$tmp/index
# Reproduce each layer without touching the driver's own index.
verify() { GIT_INDEX_FILE="$index" git -C "$driver" "$@"; }
[[ $(git -C "$driver" rev-parse HEAD) == "$revision" && -z $(git -C "$driver" ls-files --others --exclude-standard) ]]
git -C "$driver" diff --cached --quiet
verify read-tree HEAD
for patch in "${patches[@]}"; do verify apply --cached "$patch"; done
if ! verify diff --quiet; then
  # Accept only the exact 0.9/0.10 baseline or the earlier 0.8 generated checkout.
  GIT_INDEX_FILE="$index.old" git -C "$driver" read-tree HEAD
  for patch in "${patches[@]:0:3}"; do GIT_INDEX_FILE="$index.old" git -C "$driver" apply --cached "$patch"; done
  if ! GIT_INDEX_FILE="$index.old" git -C "$driver" diff --quiet; then
    GIT_INDEX_FILE="$index.old" git -C "$driver" read-tree HEAD
    GIT_INDEX_FILE="$index.old" git -C "$driver" apply --cached "$patch_dir/legacy/rtl2832.patch"
    GIT_INDEX_FILE="$index.old" git -C "$driver" diff --quiet || { echo "Unexpected RTL-SDR checkout in $driver" >&2; exit 1; }
  fi
  verify checkout-index -f include/esp_rtl_sdr.h src/esp_rtl_sdr.cpp
  verify diff --quiet
fi
rm -rf -- "$tmp"
trap - EXIT
(cd ui && bun install --frozen-lockfile && bun run build)
docker run --rm --user "$(id -u):$(id -g)" -e HOME=/tmp -e IDF_COMPONENT_CHECK_NEW_VERSION=0 -e IDF_TARGET=esp32p4 \
  -e "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.$board" \
  -v "$PWD/firmware:/project" -v "$PWD/ui/dist:/ui:ro" -w /project espressif/idf:v5.5.4 idf.py \
  -B "$build_dir" -DADSB_BOARD="$board" -DSDKCONFIG="/project/$build_dir/sdkconfig" -DADSB_PROFILE="${ADSB_PROFILE:-OFF}" build
