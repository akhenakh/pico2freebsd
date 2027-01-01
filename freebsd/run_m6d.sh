#!/bin/sh
# Boot the M6d final combined image: raw CYW43439 core 1 + FreeBSD core 0 SSH.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/.." && pwd)
sim=${SIM:-"$root/../rp2350sim/rp2350sim"}
fw=${FW:-"$root/build/freebsd.elf"}
boards=${BOARDS:-"$root/boards/pico2bsd.yaml"}
exec "$sim" -boards "$boards" -board pico2bsd -fw "$fw" \
	-seconds "${SECONDS:-120}" -wall-timeout "${WALL_TIMEOUT:-120s}" \
	-log-format text "$@"
