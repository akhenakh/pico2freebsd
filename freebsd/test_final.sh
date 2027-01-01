#!/bin/sh
# Build and verify the final image: FreeBSD kernel SSH/TCP/VFS over the raw
# CYW43439 Ethernet bridge on core 1.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/.." && pwd)
sim=${SIM:-"$root/../rp2350sim/rp2350sim"}
"$here/build_final.sh"
python3 "$root/scripts/test_freebsd_final.py" \
	--sim "$sim" --fw "$root/build/freebsd.elf"
