#!/bin/sh
# Boot the standalone kernel with the FreeBSD mbuf/netinet/TCP/UDP lo0 stack.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/.." && pwd)
sim=${SIM:-"$root/../rp2350sim/rp2350sim"}
fw=${FW:-"$root/build/freebsd-rp2350-loopback.elf"}
exec "$sim" -fw "$fw" -seconds "${SECONDS:-1}" -wall-timeout "${WALL_TIMEOUT:-10s}" \
	-log-format text "$@"
