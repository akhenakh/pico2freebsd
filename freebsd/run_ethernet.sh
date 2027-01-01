#!/bin/sh
# Boot the Ethernet bridge image: raw CYW43439 core 1 + FreeBSD core 0.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/.." && pwd)
sim=${SIM:-"$root/../rp2350sim/rp2350sim"}
fw=${FW:-"$root/build/freebsd-ethernet.elf"}
boards=${BOARDS:-"$root/boards/pico2bsd.yaml"}
exec "$sim" -boards "$boards" -board pico2bsd -fw "$fw" \
	-seconds "${SECONDS:-2}" -wall-timeout "${WALL_TIMEOUT:-25s}" \
	-log-format text "$@"
