#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
docker run --rm --user "$(id -u):$(id -g)" -e HOME=/tmp -e IDF_COMPONENT_CHECK_NEW_VERSION=0 -e IDF_TARGET=esp32p4 \
  -v "$PWD/firmware:/project" -w /project espressif/idf:v5.5.4 idf.py build
