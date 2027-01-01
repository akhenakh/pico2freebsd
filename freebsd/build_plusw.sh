#!/bin/sh
# Build the final FreeBSD/RP2350 image for the Waveshare RP2350B-Plus-W
# (RP2350B, 16 MB flash, CYW43439 on GP36-GP39).
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/.." && pwd)
PICO_BOARD=waveshare_rp2350b_plus_w "$root/build.sh" "$@"
