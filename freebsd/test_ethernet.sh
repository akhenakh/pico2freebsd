#!/bin/sh
# Build and verify the raw CYW43439 Ethernet bridge on core 1 with the real
# FreeBSD mbuf/netinet/UDP stack on core 0 doing DHCP + ARP + NTP over the air.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/.." && pwd)
# Simulator board uses the virtual AP credentials regardless of any local
# hardware build cache.
WIFI_SSID="Test Network" WIFI_PASS="secret123" ROOT_PASSWORD="freebsd"
export WIFI_SSID WIFI_PASS ROOT_PASSWORD
sim=${SIM:-"$root/../rp2350sim/rp2350sim"}
boards=${BOARDS:-"$root/boards/pico2bsd.yaml"}
"$here/build_ethernet.sh"
log=$(mktemp /tmp/opencode/freebsd-ethernet.XXXXXX.log)
trap 'rm -f "$log"' EXIT
timeout 30 "$sim" -boards "$boards" -board pico2bsd \
	-fw "$root/build/freebsd-ethernet.elf" \
	-seconds 2 -wall-timeout 25s -log-format text \
	-expect "FreeBSD 15.2-RELEASE-p0 RP2350 (Cortex-M33) arm" \
	-expect "rp2350: ULE scheduler and locks initialized" \
	-expect "rp2350: VFS/ramfs/syscall/userland self-test passed" \
	-expect "rp2350: lo0: up, loopback 127.0.0.1/8 (FreeBSD mbuf/socket/netinet)" \
	-expect "rp2350: mbuf/socket/netinet loopback self-test passed" \
	-expect "rp2350: et0: raw Ethernet bridge up" \
	-expect "rp2350: DHCP lease 10.0.2.15 mask 255.255.255.0 gw 10.0.2.2" \
	-expect "rp2350: et0: ARP 10.0.2.2 resolved" \
	-expect "rp2350: et0: UDP/NTP self-test passed" \
	-expect "rp2350: locking/sleepqueue/callout self-test passed" \
	-stop-on-expect >"$log" 2>/dev/null
cat "$log"
echo "FreeBSD/RP2350 raw Ethernet/DHCP/NTP test OK"
