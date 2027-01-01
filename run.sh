#!/bin/sh
# Boot the final FreeBSD/RP2350 image on rp2350sim and keep it running so
# you can connect (ssh -p 2222 root@127.0.0.1) from another terminal.
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
sim=${SIM:-"$here/../rp2350sim/rp2350sim"}
board=${BOARD:-${PICO2BSD_BOARD:-pico2bsd}}
if [ "$board" = "pico2bsd" ]; then
	board_yaml=${BOARDS:-"$here/boards/pico2bsd.yaml"}
	fw=${FW:-"$here/build/pico2bsd.elf"}
else
	board_yaml=${BOARDS:-"$here/boards/$board.yaml"}
	fw=${FW:-"$here/build/pico2bsd-$board.elf"}
fi
virtual_seconds=${VIRTUAL_SECONDS:-3600}
wall_timeout=${WALL_TIMEOUT:-0}

exec "$sim" \
  -boards "$board_yaml" -board "$board" \
  -fw "$fw" \
  -seconds "$virtual_seconds" -wall-timeout "$wall_timeout" \
  -log-format text "$@"
