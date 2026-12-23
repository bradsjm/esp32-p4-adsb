#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
# Select one board profile or all profiles. The default preserves the C5 build.
board=${1-c5}
# Include merge-bin when building release images for any supported board.
actions=(build)
# Build one release image pair per hardware profile.
all_boards=(c5 c6 eth)
# Validate arguments before touching the RTL-SDR checkout or UI build.
valid_board=0
# Keep explicit Wi-Fi-only builds for receivers that require the old OTA identity.
for candidate in "${all_boards[@]}" c5-wifi c6-wifi all; do
  if [[ $board == "$candidate" ]]; then
    valid_board=1
    break
  fi
done
if [[ $# -gt 2 || $valid_board -ne 1 ]]; then
  echo "Usage: $0 [c5|c5-wifi|c6|c6-wifi|eth|all] [--release]" >&2
  exit 1
fi
if [[ $# == 2 ]]; then
  if [[ $2 != --release ]]; then
    echo "Usage: $0 [c5|c5-wifi|c6|c6-wifi|eth|all] [--release]" >&2
    exit 1
  fi
  actions+=(merge-bin)
fi
# Resolve the target list for single-board or all-board invocations.
if [[ $board == all ]]; then
  targets=("${all_boards[@]}")
else
  targets=("$board")
fi
# Keep the qualified USB driver local to this build, with the qualified V3 live tuner path.
revision=f24844cf579fab1b74137edc80901f1c502cc478
driver=firmware/components/esp_rtl_sdr
# Apply the receiver changes to the pinned upstream release.
patch="$PWD/firmware/patches/esp_rtl_sdr/receiver.patch"
# Track temporary directories so cleanup removes only what this script created.
tmp_dirs=()
# Remove any temporary directories on exit.
cleanup() {
  for dir in "${tmp_dirs[@]}"; do
    if [[ -n $dir && -e $dir ]]; then
      rm -rf -- "$dir"
    fi
  done
}
trap cleanup EXIT
if [[ ! -e $driver ]]; then
  mkdir -p firmware/components
  tmp=$(mktemp -d firmware/components/.rtl.XXXXXXXX)
  tmp_dirs+=("$tmp")
  git -c advice.detachedHead=false clone --quiet --depth 1 --branch v0.99 https://github.com/hardcoreerik/esp-rtl-sdr.git "$tmp"
  [[ $(git -C "$tmp" rev-parse HEAD) == "$revision" ]] || { echo 'Unexpected RTL-SDR revision' >&2; exit 1; }
  git -C "$tmp" apply "$patch"
  mv "$tmp" "$driver"
fi
# Compare the patched source byte for byte and reject other checkout changes.
tmp=$(mktemp -d firmware/components/.verify.XXXXXXXX)
tmp_dirs+=("$tmp")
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
# Build the shared web interface once before compiling firmware targets.
(cd ui && bun install --frozen-lockfile && bun run build)
# Compile each requested board profile in its own build directory.
for target in "${targets[@]}"; do
  case $target in
    c5) build_dir=build ;;
    *) build_dir=build-$target ;;
  esac
  mkdir -p "firmware/$build_dir"
  # Regenerate release settings from tracked defaults without replacing local settings.
  sdkconfig="$build_dir/sdkconfig"
  config_dir=""
  if [[ ${2-} == --release ]]; then
    # Keep the generated configuration inside the Docker mount.
    config_dir=$(mktemp -d "firmware/$build_dir/release-config.XXXXXXXX")
    tmp_dirs+=("$config_dir")
    sdkconfig="${config_dir#firmware/}/sdkconfig"
  fi
  docker run --rm --user "$(id -u):$(id -g)" -e HOME=/tmp -e IDF_COMPONENT_CHECK_NEW_VERSION=0 -e IDF_TARGET=esp32p4 \
    -e "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.${target%-wifi}" \
    -v "$PWD/firmware:/project" -v "$PWD/ui/dist:/ui:ro" -w /project espressif/idf:v5.5.4 idf.py \
    -B "$build_dir" -DADSB_BOARD="$target" -DSDKCONFIG="/project/$sdkconfig" "${actions[@]}"
  if [[ -n $config_dir ]]; then
    rm -rf -- "$config_dir"
  fi
done
