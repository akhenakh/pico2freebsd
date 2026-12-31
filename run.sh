#!/bin/sh
# Boot FreeBSD/RP2350 on rp2350sim and stop at the shell prompt.
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
sim=${SIM:-"$here/../rp2350sim/rp2350sim"}
board_yaml=${BOARDS:-"$here/boards/pico2bsd.yaml"}
fw=${FW:-"$here/build/pico2bsd.elf"}
virtual_seconds=${VIRTUAL_SECONDS:-30}
wall_timeout=${WALL_TIMEOUT:-30s}

exec "$sim" \
  -boards "$board_yaml" -board pico2bsd \
  -fw "$fw" \
  -seconds "$virtual_seconds" -wall-timeout "$wall_timeout" \
  -log-format text -expect "pico2bsd# " -stop-on-expect "$@"
