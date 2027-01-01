#!/bin/sh
# Build and verify the final image on the Waveshare RP2350B-Plus-W board.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/.." && pwd)
# Simulator board uses the virtual AP credentials regardless of any local
# hardware build cache.
WIFI_SSID="Test Network" WIFI_PASS="secret123" ROOT_PASSWORD="freebsd"
export WIFI_SSID WIFI_PASS ROOT_PASSWORD
sim=${SIM:-"$root/../rp2350sim/rp2350sim"}
PICO_BOARD=waveshare_rp2350b_plus_w "$root/build.sh"
python3 "$root/scripts/test_freebsd_final.py" \
	--sim "$sim" \
	--fw "$root/build/freebsd-waveshare_rp2350b_plus_w.elf" \
	--boards "$root/boards/waveshare_rp2350b_plus_w.yaml" \
	--board waveshare_rp2350b_plus_w
