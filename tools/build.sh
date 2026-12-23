#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
# Select one board profile. The default preserves the existing C5 build.
board=${1-c5}
# Merge only the supported board's release build.
actions=(build)
if [[ $# == 2 && $board == c5 && $2 == --release ]]; then
  actions+=(merge-bin)
elif [[ $# -gt 1 || ($board != c5 && $board != c6 && $board != eth && $board != c5-wifi && $board != c6-wifi) ]]; then
  echo "Usage: $0 [c5 [--release]|c6|eth|c5-wifi|c6-wifi]" >&2
  exit 1
fi
case $board in
  c5) build_dir=build ;;
  *) build_dir=build-$board ;;
esac
mkdir -p "firmware/$build_dir"
# Keep the qualified USB driver local to this build, with the qualified V3 live tuner path.
revision=f24844cf579fab1b74137edc80901f1c502cc478
driver=firmware/components/esp_rtl_sdr
# Apply the receiver changes to the pinned upstream release.
patch="$PWD/firmware/patches/esp_rtl_sdr/receiver.patch"
if [[ ! -e $driver ]]; then
  mkdir -p firmware/components
  tmp=$(mktemp -d firmware/components/.rtl.XXXXXXXX)
  trap 'rm -rf -- "$tmp"' EXIT
  git -c advice.detachedHead=false clone --quiet --depth 1 --branch v0.99 https://github.com/hardcoreerik/esp-rtl-sdr.git "$tmp"
  [[ $(git -C "$tmp" rev-parse HEAD) == "$revision" ]] || { echo 'Unexpected RTL-SDR revision' >&2; exit 1; }
  git -C "$tmp" apply "$patch"
  mv "$tmp" "$driver"
  trap - EXIT
fi
# Compare the patched source byte for byte and reject other checkout changes.
tmp=$(mktemp -d firmware/components/.verify.XXXXXXXX)
trap 'rm -rf -- "$tmp"' EXIT
index=$PWD/$tmp/index
# Reproduce the patch without touching the driver's own index.
verify() { GIT_INDEX_FILE="$index" git -C "$driver" "$@"; }
[[ $(git -C "$driver" rev-parse HEAD) == "$revision" && -z $(git -C "$driver" ls-files --others --exclude-standard) ]]
git -C "$driver" diff --cached --quiet
verify read-tree HEAD
verify apply --cached "$patch"
if ! verify diff --quiet; then
  echo "Unexpected RTL-SDR checkout in $driver" >&2
  exit 1
fi
rm -rf -- "$tmp"
trap - EXIT
(cd ui && bun install --frozen-lockfile && bun run build)
# Regenerate release settings from tracked defaults without replacing local settings.
sdkconfig="$build_dir/sdkconfig"
if [[ ${2-} == --release ]]; then
  # Keep the generated configuration inside the Docker mount.
  config_dir=$(mktemp -d "firmware/$build_dir/release-config.XXXXXXXX")
  trap 'rm -rf -- "$config_dir"' EXIT
  sdkconfig="${config_dir#firmware/}/sdkconfig"
fi
docker run --rm --user "$(id -u):$(id -g)" -e HOME=/tmp -e IDF_COMPONENT_CHECK_NEW_VERSION=0 -e IDF_TARGET=esp32p4 \
  -e "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.${board%-wifi}" \
  -v "$PWD/firmware:/project" -v "$PWD/ui/dist:/ui:ro" -w /project espressif/idf:v5.5.4 idf.py \
  -B "$build_dir" -DADSB_BOARD="$board" -DSDKCONFIG="/project/$sdkconfig" "${actions[@]}"
