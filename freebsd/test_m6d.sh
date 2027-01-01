#!/bin/sh
# Build and verify final M6d: FreeBSD kernel SSH/TCP/VFS over the raw
# CYW43439 Ethernet bridge on core 1.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/.." && pwd)
sim=${SIM:-"$root/../rp2350sim/rp2350sim"}
"$here/build_m6d.sh"
python3 "$root/scripts/test_freebsd_m6d.py" \
	--sim "$sim" --fw "$root/build/freebsd.elf"
