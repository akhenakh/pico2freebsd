#!/bin/sh
# Build and verify the real FreeBSD mbuf/socket/netinet/TCP/UDP stack over
# lo0 on standalone core 0.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/.." && pwd)
sim=${SIM:-"$root/../rp2350sim/rp2350sim"}
RP2350_NET_LOOPBACK=1 "$here/build.sh"
log=$(mktemp /tmp/opencode/freebsd-loopback.XXXXXX.log)
trap 'rm -f "$log"' EXIT
timeout 15 "$sim" -fw "$root/build/freebsd-rp2350-loopback.elf" \
	-seconds 1 -wall-timeout 12s -log-format text \
	-expect "FreeBSD 15.2-RELEASE-p0 RP2350 (Cortex-M33) arm" \
	-expect "rp2350: ULE scheduler and locks initialized" \
	-expect "rp2350: VM:" \
	-expect "rp2350: UMA malloc/free self-test passed" \
	-expect "rp2350: VFS/ramfs/syscall/userland self-test passed" \
	-expect "rp2350: lo0: up, loopback 127.0.0.1/8 (FreeBSD mbuf/socket/netinet)" \
	-expect "rp2350: TCP loopback self-test passed" \
	-expect "rp2350: UDP loopback self-test passed" \
	-expect "rp2350: mbuf/socket/netinet loopback self-test passed" \
	-expect "rp2350: locking/sleepqueue/callout self-test passed" \
	-stop-on-expect >"$log" 2>/dev/null
cat "$log"
echo "FreeBSD/RP2350 loopback network test OK"
