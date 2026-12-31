#!/bin/sh
# Build the FreeBSD/RP2350 firmware image.
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PICO_SDK_PATH=${PICO_SDK_PATH:-/usr/share/pico-sdk}
PICO_BOARD=${PICO_BOARD:-pico2_w}
BUILD_DIR=${BUILD_DIR:-"$here/build"}
SSID=${WIFI_SSID-Test Network}
PASS=${WIFI_PASS-secret123}
ROOT_PASSWORD=${ROOT_PASSWORD-freebsd}

cmake -S "$here" -B "$BUILD_DIR" -G Ninja \
  -DPICO_SDK_PATH="$PICO_SDK_PATH" \
  -DPICO_BOARD="$PICO_BOARD" \
  -DCMAKE_BUILD_TYPE=Release \
  -DPICO2BSD_WIFI_SSID="$SSID" \
  -DPICO2BSD_WIFI_PASS="$PASS" \
  -DPICO2BSD_ROOT_PASSWORD="$ROOT_PASSWORD"
cmake --build "$BUILD_DIR"

ls -l "$BUILD_DIR/pico2bsd.elf" "$BUILD_DIR/pico2bsd.uf2"
