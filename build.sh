#!/bin/sh
# Build the final FreeBSD/RP2350 image: FreeBSD kernel SSH/TCP/VFS on core 0
# and the raw CYW43439 Ethernet bridge on core 1.
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
board=${PICO_BOARD:-pico2_w}
ROOT_PASSWORD=${ROOT_PASSWORD-freebsd} PICO_BOARD="$board" \
	"$here/freebsd/build_final.sh"
if [ "$board" = "pico2_w" ]; then
	cp "$here/build/freebsd.elf" "$here/build/pico2bsd.elf"
	ls -l "$here/build/pico2bsd.elf" "$here/build/freebsd.elf"
else
	cp "$here/build/freebsd-$board.elf" "$here/build/pico2bsd-$board.elf"
	ls -l "$here/build/pico2bsd-$board.elf" "$here/build/freebsd-$board.elf"
fi
