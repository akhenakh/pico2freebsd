#!/bin/sh
# Build and verify M6a: real FreeBSD mbuf/socket/netinet/TCP/UDP over lo0
# on standalone core 0.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/.." && pwd)
sim=${SIM:-"$root/../rp2350sim/rp2350sim"}
M6_NET=1 "$here/build.sh"
log=$(mktemp /tmp/opencode/freebsd-m6.XXXXXX.log)
trap 'rm -f "$log"' EXIT
timeout 15 "$sim" -fw "$root/build/freebsd-rp2350-m6.elf" \
	-seconds 1 -wall-timeout 12s -log-format text \
	-expect "FreeBSD 15.2-RELEASE-p0 RP2350 (Cortex-M33) arm" \
	-expect "rp2350: FreeBSD M3 ULE scheduler + locks ready" \
	-expect "rp2350: FreeBSD VM:" \
	-expect "rp2350: FreeBSD UMA malloc/free selftest OK" \
	-expect "rp2350: M4 VFS/ramfs/syscall/userland selftest OK" \
	-expect "rp2350: M6 lo0 up (127.0.0.1/8, FreeBSD mbuf/netinet/socket)" \
	-expect "rp2350: M6 TCP loopback send/recv/accept OK" \
	-expect "rp2350: M6 UDP loopback send/recv OK" \
	-expect "rp2350: M6 FreeBSD mbuf/socket/netinet loopback selftest OK" \
	-expect "rp2350: M3 kthread/mutex/sx/sleepq/callout selftest OK" \
	-stop-on-expect >"$log" 2>/dev/null
cat "$log"
echo "M6a OK (M1-M6)"
