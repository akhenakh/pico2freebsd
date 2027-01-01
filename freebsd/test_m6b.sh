#!/bin/sh
# Build and verify M6b: raw CYW43439 Ethernet bridge on core 1 with the real
# FreeBSD mbuf/netinet/UDP stack on core 0 doing ARP + NTP over the air.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/.." && pwd)
sim=${SIM:-"$root/../rp2350sim/rp2350sim"}
boards=${BOARDS:-"$root/boards/pico2bsd.yaml"}
"$here/build_m6b.sh"
log=$(mktemp /tmp/opencode/freebsd-m6b.XXXXXX.log)
trap 'rm -f "$log"' EXIT
timeout 30 "$sim" -boards "$boards" -board pico2bsd \
	-fw "$root/build/freebsd-m6b.elf" \
	-seconds 2 -wall-timeout 25s -log-format text \
	-expect "FreeBSD 15.2-RELEASE-p0 RP2350 (Cortex-M33) arm" \
	-expect "rp2350: FreeBSD M3 ULE scheduler + locks ready" \
	-expect "rp2350: M4 VFS/ramfs/syscall/userland selftest OK" \
	-expect "rp2350: M6 lo0 up (127.0.0.1/8, FreeBSD mbuf/netinet/socket)" \
	-expect "rp2350: M6 FreeBSD mbuf/socket/netinet loopback selftest OK" \
	-expect "rp2350: M6b raw Ethernet et0 up" \
	-expect "rp2350: M7a DHCP lease 10.0.2.15 mask 255.255.255.0 gw 10.0.2.2" \
	-expect "rp2350: M6b ARP 10.0.2.2 resolved" \
	-expect "rp2350: M6b raw Ethernet UDP/NTP selftest OK" \
	-expect "rp2350: M3 kthread/mutex/sx/sleepq/callout selftest OK" \
	-stop-on-expect >"$log" 2>/dev/null
cat "$log"
echo "M6b OK"
