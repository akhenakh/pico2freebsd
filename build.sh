#!/bin/sh
# Build the final FreeBSD/RP2350 image: FreeBSD kernel SSH/TCP/VFS on core 0
# and the raw CYW43439 Ethernet bridge on core 1.
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT_PASSWORD=${ROOT_PASSWORD-freebsd} "$here/freebsd/build_m6d.sh"
cp "$here/build/freebsd.elf" "$here/build/pico2bsd.elf"
ls -l "$here/build/pico2bsd.elf" "$here/build/freebsd.elf"
