#!/bin/sh
# Boot the M5 combined FreeBSD core0 + Pico SDK network core1 image.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/.." && pwd)
sim=${SIM:-"$root/../rp2350sim/rp2350sim"}
fw=${FW:-"$root/build/freebsd-m5.elf"}
boards=${BOARDS:-"$root/boards/pico2bsd.yaml"}
exec "$sim" -boards "$boards" -board pico2bsd -fw "$fw" \
	-seconds "${SECONDS:-30}" -wall-timeout "${WALL_TIMEOUT:-30s}" \
	-log-format text "$@"
