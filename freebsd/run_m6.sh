#!/bin/sh
# Boot the standalone M6a kernel with real FreeBSD mbuf/netinet/TCP/UDP lo0.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/.." && pwd)
sim=${SIM:-"$root/../rp2350sim/rp2350sim"}
fw=${FW:-"$root/build/freebsd-rp2350-m6.elf"}
exec "$sim" -fw "$fw" -seconds "${SECONDS:-1}" -wall-timeout "${WALL_TIMEOUT:-10s}" \
	-log-format text "$@"
