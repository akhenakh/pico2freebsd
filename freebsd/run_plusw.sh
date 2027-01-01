#!/bin/sh
# Boot the Waveshare RP2350B-Plus-W image on rp2350sim.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/.." && pwd)
BOARD=waveshare_rp2350b_plus_w exec "$root/run.sh" "$@"
