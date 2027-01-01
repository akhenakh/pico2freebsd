#!/bin/sh
# Build and boot the FreeBSD/RP2350 kernel on rp2350sim and assert the real
# FreeBSD SYSINIT boot path plus VM/UMA/malloc probes.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/.." && pwd)
sim=${SIM:-"$root/../rp2350sim/rp2350sim"}
"$here/build.sh"
log=$(mktemp /tmp/opencode/freebsd-base.XXXXXX.log)
trap 'rm -f "$log"' EXIT
timeout 10 "$sim" -fw "$root/build/freebsd-rp2350.elf" \
	-seconds 1 -wall-timeout 10s -log-format text \
	-expect "Copyright (c) 1992-2025 The FreeBSD Project." \
	-expect "FreeBSD 15.2-RELEASE-p0 RP2350 (Cortex-M33) arm" \
	-expect "rp2350: ULE scheduler and locks initialized" \
	-expect "rp2350: VM:" \
	-expect "rp2350: UMA malloc/free self-test passed" \
	-expect "rp2350: loaded" \
	-expect "rp2350: VFS/ramfs/syscall/userland self-test passed" \
	-expect "rp2350: locking/sleepqueue/callout self-test passed" \
	-expect "rp2350: Cortex-M33 machine dependent initialization complete" \
	-stop-on-expect >"$log" 2>/dev/null
cat "$log"
echo "FreeBSD/RP2350 boot/VM/scheduler/VFS test OK"
