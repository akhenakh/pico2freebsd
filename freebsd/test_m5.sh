#!/bin/sh
# Build and verify the M5 dual-core image: FreeBSD core 0 + Pico SDK
# CYW43439/lwIP/SSH core 1 over SRAM mailboxes.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/.." && pwd)
sim=${SIM:-"$root/../rp2350sim/rp2350sim"}
"$here/build_m5.sh"
python3 "$here/../scripts/test_freebsd_m5.py" \
	--sim "$sim" --fw "$root/build/freebsd-m5.elf"
