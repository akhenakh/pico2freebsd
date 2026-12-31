#!/bin/sh
# Build and boot the FreeBSD/RP2350 kernel on rp2350sim and assert the real
# FreeBSD SYSINIT boot path plus VM/UMA/malloc probes.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/.." && pwd)
sim=${SIM:-"$root/../rp2350sim/rp2350sim"}
"$here/build.sh"
log=$(mktemp /tmp/opencode/freebsd-m1.XXXXXX.log)
trap 'rm -f "$log"' EXIT
timeout 10 "$sim" -fw "$root/build/freebsd-rp2350.elf" \
	-seconds 1 -wall-timeout 10s -log-format text \
	-expect "Copyright (c) 1992-2025 The FreeBSD Project." \
	-expect "FreeBSD 15.2-RELEASE-p0 RP2350 (Cortex-M33) arm" \
	-expect "rp2350: FreeBSD M3 ULE scheduler + locks ready" \
	-expect "rp2350: FreeBSD VM:" \
	-expect "rp2350: FreeBSD UMA malloc/free selftest OK" \
	-expect "rp2350: M4 loaded 1519-byte userland image" \
	-expect "rp2350: M4 VFS/ramfs/syscall/userland selftest OK" \
	-expect "rp2350: M3 kthread/mutex/sx/sleepq/callout selftest OK" \
	-expect "rp2350: Cortex-M33 machine layer ready (M1 SYSINIT)" \
	-stop-on-expect >"$log" 2>/dev/null
cat "$log"
echo "M4 OK (M1-M4)"
